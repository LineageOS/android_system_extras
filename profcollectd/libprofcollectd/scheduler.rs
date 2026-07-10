//
// Copyright (C) 2021 The Android Open Source Project
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//      http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//

//! ProfCollect tracing scheduler.

use std::fs;
use std::mem;
use std::os::unix::fs::MetadataExt;
use std::path::Path;
use std::sync::Arc;
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant};

use crate::config::{Config, LOG_FILE, PROFILE_OUTPUT_DIR, TRACE_OUTPUT_DIR, get_sampling_period};
use crate::trace_provider::{self, TraceProvider};
use anyhow::{Context, Result, anyhow};

const PER_USER_RANGE: u32 = 100_000;

pub struct Scheduler {
    /// The preferred trace provider for the system.
    trace_provider: Arc<Mutex<dyn TraceProvider + Send>>,
    provider_ready_callbacks: Arc<Mutex<Vec<Box<dyn FnOnce() + Send>>>>,
}

impl Scheduler {
    pub fn new() -> Result<Self> {
        let p = trace_provider::get_trace_provider()?;
        p.lock().map_err(|e| anyhow!(e.to_string()))?.set_log_file(&LOG_FILE);
        Ok(Scheduler {
            trace_provider: p,
            provider_ready_callbacks: Arc::new(Mutex::new(Vec::new())),
        })
    }

    pub fn trace_system(&self, config: &Config, tag: &str, sampling_period: i32) -> Result<()> {
        let trace_provider = self.trace_provider.clone();
        let duration = match sampling_period {
            0 => get_sampling_period(),
            _ => Duration::from_millis(sampling_period as u64),
        };
        if check_space_limit(&TRACE_OUTPUT_DIR, config)? {
            trace_provider.lock().unwrap().trace_system(
                &TRACE_OUTPUT_DIR,
                tag,
                &duration,
                &config.binary_filter,
            );
        }
        Ok(())
    }

    pub fn trace_process(
        &self,
        config: &Config,
        tag: &str,
        processes: &str,
        samplng_period: i32,
    ) -> Result<()> {
        let trace_provider = self.trace_provider.clone();
        let duration = match samplng_period {
            0 => get_sampling_period(),
            _ => Duration::from_millis(samplng_period as u64),
        };
        if check_space_limit(&TRACE_OUTPUT_DIR, config)? {
            trace_provider.lock().unwrap().trace_process(
                &TRACE_OUTPUT_DIR,
                tag,
                &duration,
                processes,
            );
        }
        Ok(())
    }

    pub fn trace_app(
        &self,
        config: &Config,
        tag: &str,
        package_name: &str,
        user_id: i32,
        sampling_period: i32,
    ) -> Result<()> {
        let app_info = simpleperf_profcollect::get_app_info(package_name)
            .ok_or_else(|| anyhow!("Package not found: {} (user {})", package_name, user_id))?;

        if !app_info.profileable {
            return Err(anyhow!("Package {} (user {}) is not profileable", package_name, user_id));
        }

        let uid = (user_id as u32) * PER_USER_RANGE + app_info.app_id;
        let pids = get_pids_for_uid(uid)?;
        if pids.is_empty() {
            return Err(anyhow!("No running processes found for {} (UID {})", package_name, uid));
        }
        let pids_str = pids.iter().map(|p| p.to_string()).collect::<Vec<_>>().join(",");

        let trace_provider = self.trace_provider.clone();
        let duration = match sampling_period {
            0 => get_sampling_period(),
            _ => Duration::from_millis(sampling_period as u64),
        };
        if check_space_limit(&TRACE_OUTPUT_DIR, config)? {
            trace_provider.lock().unwrap().trace_process(
                &TRACE_OUTPUT_DIR,
                tag,
                &duration,
                &pids_str,
            );
        }
        Ok(())
    }

    pub fn process(&self, config: &Config) -> Result<()> {
        let trace_provider = self.trace_provider.clone();
        trace_provider
            .lock()
            .unwrap()
            .process(&TRACE_OUTPUT_DIR, &PROFILE_OUTPUT_DIR, &config.binary_filter)
            .context("Failed to process profiles.")?;
        Ok(())
    }

    pub fn get_trace_provider_name(&self) -> &'static str {
        self.trace_provider.lock().unwrap().get_name()
    }

    pub fn is_provider_ready(&self) -> bool {
        self.trace_provider.lock().unwrap().is_ready()
    }

    pub fn register_provider_ready_callback(&self, cb: Box<dyn FnOnce() + Send>) {
        let mut locked_callbacks = self.provider_ready_callbacks.lock().unwrap();
        locked_callbacks.push(cb);
        if locked_callbacks.len() == 1 {
            self.start_thread_waiting_for_provider_ready();
        }
    }

    fn start_thread_waiting_for_provider_ready(&self) {
        let provider = self.trace_provider.clone();
        let callbacks = self.provider_ready_callbacks.clone();

        thread::spawn(move || {
            let start_time = Instant::now();
            loop {
                let elapsed = Instant::now().duration_since(start_time);
                if provider.lock().unwrap().is_ready() {
                    break;
                }
                // Decide check period based on how long we have waited:
                // For the first 10s waiting, check every 100ms (likely to work on EVT devices).
                // For the first 10m waiting, check every 10s (likely to work on DVT devices).
                // For others, check every 10m.
                let sleep_duration = if elapsed < Duration::from_secs(10) {
                    Duration::from_millis(100)
                } else if elapsed < Duration::from_secs(60 * 10) {
                    Duration::from_secs(10)
                } else {
                    Duration::from_secs(60 * 10)
                };
                thread::sleep(sleep_duration);
            }

            let mut locked_callbacks = callbacks.lock().unwrap();
            let v = mem::take(&mut *locked_callbacks);
            for cb in v {
                cb();
            }
        });
    }

    pub fn clear_trace_log(&self) -> Result<()> {
        let provider = self.trace_provider.lock().map_err(|e| anyhow!(e.to_string()))?;
        provider.reset_log_file();
        let mut result = Ok(());
        if LOG_FILE.exists() {
            result = fs::remove_file(*LOG_FILE).map_err(|e| anyhow!(e));
        }
        provider.set_log_file(&LOG_FILE);
        result
    }
}

/// Run if space usage is under limit.
fn check_space_limit(path: &Path, config: &Config) -> Result<bool> {
    // Returns the size of a directory, non-recursive.
    let dir_size = |path| -> Result<u64> {
        fs::read_dir(path)?.try_fold(0, |acc, file| {
            let metadata = file?.metadata()?;
            let size = if metadata.is_file() { metadata.len() } else { 0 };
            Ok(acc + size)
        })
    };

    if dir_size(path)? > config.max_trace_limit_mb * 1024 * 1024 {
        log::error!("trace storage exhausted.");
        return Ok(false);
    }
    Ok(true)
}

fn get_pids_for_uid(uid: u32) -> Result<Vec<i32>> {
    let mut pids = Vec::new();
    for entry in fs::read_dir("/proc")? {
        let entry = entry?;
        let path = entry.path();
        if !path.is_dir() {
            continue;
        }
        let filename = path.file_name().and_then(|s| s.to_str());
        let pid = match filename {
            Some(s) => match s.parse::<i32>() {
                Ok(p) => p,
                Err(_) => continue,
            },
            None => continue,
        };

        // Check UID using directory metadata owner.
        if let Ok(metadata) = entry.metadata() {
            if metadata.uid() == uid {
                pids.push(pid);
            }
        }
    }
    Ok(pids)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_get_pids_for_uid() {
        let my_uid = nix::unistd::getuid().as_raw();
        let my_pid = std::process::id() as i32;

        let pids = get_pids_for_uid(my_uid).unwrap();
        assert!(pids.contains(&my_pid));
    }
}
