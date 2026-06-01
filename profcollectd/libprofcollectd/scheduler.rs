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
use std::path::Path;
use std::sync::Arc;
use std::sync::Mutex;
use std::thread;
use std::time::{Duration, Instant};

use crate::config::{Config, LOG_FILE, PROFILE_OUTPUT_DIR, TRACE_OUTPUT_DIR, get_sampling_period};
use crate::trace_provider::{self, TraceProvider};
use anyhow::{Context, Result, anyhow};

const PER_USER_RANGE: i32 = 100_000;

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
        let pids = get_pids_for_package(package_name, user_id)?;
        if pids.is_empty() {
            return Err(anyhow!(
                "No running processes found for {} (user {})",
                package_name,
                user_id
            ));
        }
        let pids_str = pids.iter().map(|p| p.to_string()).collect::<Vec<_>>().join(",");

        let trace_provider = self.trace_provider.clone();
        let duration = match sampling_period {
            0 => get_sampling_period(),
            _ => Duration::from_millis(sampling_period as u64),
        };
        if check_space_limit(&TRACE_OUTPUT_DIR, config)? {
            trace_provider.lock().unwrap().trace_app(&TRACE_OUTPUT_DIR, tag, &duration, &pids_str);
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

fn get_pids_for_package(package_name: &str, user_id: i32) -> Result<Vec<i32>> {
    get_pids_for_package_internal(Path::new("/proc"), package_name, user_id)
}

fn get_pids_for_package_internal(
    proc_path: &Path,
    package_name: &str,
    user_id: i32,
) -> Result<Vec<i32>> {
    let mut pids = Vec::new();
    for entry in fs::read_dir(proc_path)? {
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

        // Check command line
        let cmdline_path = path.join("cmdline");
        let cmdline = match fs::read_to_string(cmdline_path) {
            Ok(s) => s,
            Err(_) => continue,
        };
        // cmdline is null-terminated, we only care about the first part (argv[0])
        let process_name = cmdline.split('\0').next().unwrap_or("");
        if process_name.is_empty() {
            continue;
        }
        // Extract package name from process name (remove :argv parts if any)
        let pkg = process_name.split(':').next().unwrap_or("");
        if pkg != package_name {
            continue;
        }

        // Check UID
        let status_path = path.join("status");
        let status = match fs::read_to_string(status_path) {
            Ok(s) => s,
            Err(_) => continue,
        };
        let mut uid = None;
        for line in status.lines() {
            if line.starts_with("Uid:") {
                let parts: Vec<&str> = line.split_whitespace().collect();
                if parts.len() >= 2 {
                    if let Ok(u) = parts[1].parse::<i32>() {
                        uid = Some(u);
                        break;
                    }
                }
            }
        }
        if let Some(u) = uid {
            // UID = user_id * PER_USER_RANGE + app_id
            if u / PER_USER_RANGE == user_id {
                pids.push(pid);
            }
        }
    }
    Ok(pids)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs::{create_dir, write};
    use tempfile::tempdir;

    #[test]
    fn test_get_pids_for_package() {
        let dir = tempdir().unwrap();
        let proc_path = dir.path();

        // Create fake process 100: com.example.app, uid 10123 (user 0)
        let pid100_dir = proc_path.join("100");
        create_dir(&pid100_dir).unwrap();
        write(pid100_dir.join("cmdline"), "com.example.app\0").unwrap();
        write(pid100_dir.join("status"), "Name:   app\nUid:    10123   10123   10123   10123\n")
            .unwrap();

        // Create fake process 200: com.example.app:remote, uid 10123 (user 0)
        let pid200_dir = proc_path.join("200");
        create_dir(&pid200_dir).unwrap();
        write(pid200_dir.join("cmdline"), "com.example.app:remote\0").unwrap();
        write(
            pid200_dir.join("status"),
            "Name:   app:remote\nUid:    10123   10123   10123   10123\n",
        )
        .unwrap();

        // Create fake process 300: com.example.other, uid 10123 (user 0)
        let pid300_dir = proc_path.join("300");
        create_dir(&pid300_dir).unwrap();
        write(pid300_dir.join("cmdline"), "com.example.other\0").unwrap();
        write(pid300_dir.join("status"), "Name:   other\nUid:    10123   10123   10123   10123\n")
            .unwrap();

        // Create fake process 400: com.example.app, uid 210123 (user 2)
        let pid400_dir = proc_path.join("400");
        create_dir(&pid400_dir).unwrap();
        write(pid400_dir.join("cmdline"), "com.example.app\0").unwrap();
        let uid400 = 2 * PER_USER_RANGE + 10123;
        write(
            pid400_dir.join("status"),
            format!("Name:   app\nUid:    {uid400}   {uid400}   {uid400}   {uid400}\n"),
        )
        .unwrap();

        // Test user 0
        let pids = get_pids_for_package_internal(proc_path, "com.example.app", 0).unwrap();
        assert_eq!(pids.len(), 2);
        assert!(pids.contains(&100));
        assert!(pids.contains(&200));

        // Test user 2
        let pids = get_pids_for_package_internal(proc_path, "com.example.app", 2).unwrap();
        assert_eq!(pids, vec![400]);

        // Test non-existent package
        let pids = get_pids_for_package_internal(proc_path, "com.example.nonexistent", 0).unwrap();
        assert!(pids.is_empty());
    }
}
