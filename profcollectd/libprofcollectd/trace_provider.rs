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

//! ProfCollect trace provider trait and helper functions.

mod logging;
mod simpleperf_common;
mod simpleperf_etm;
mod simpleperf_lbr;

use anyhow::{Result, anyhow};
use chrono::Utc;
use nix::libc::{c_int, mallopt};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use logging::LoggingTraceProvider;
use simpleperf_etm::SimpleperfEtmTraceProvider;
use simpleperf_lbr::SimpleperfLbrTraceProvider;

pub trait TraceProvider {
    fn get_name(&self) -> &'static str;
    fn is_ready(&self) -> bool;
    fn trace_system(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        binary_filter: &str,
    ) -> Result<PathBuf>;
    fn trace_process(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        processes: &str,
    ) -> Result<PathBuf>;
    fn process(&self, trace_dir: &Path, profile_dir: &Path, binary_filter: &str) -> Result<()>;
    fn set_log_file(&self, filename: &Path);
    fn reset_log_file(&self);
}

pub fn prune_memory() {
    // M_PURGE is defined as -101 in Android's <malloc.h>
    // It forces the allocator (Scudo or jemalloc) to release cached pages to the OS.
    const M_PURGE: c_int = -101;
    // SAFETY: mallopt is a standard allocator control function. M_PURGE is a valid
    // option in Android's bionic to release cached memory, and 0 is a valid placeholder
    // value for the second argument.
    unsafe {
        // The second argument is ignored for M_PURGE, but 0 is standard.
        // Returns 1 on success, 0 on failure.
        let result = mallopt(M_PURGE, 0);
        if result != 1 {
            log::warn!("Failed to purge memory via mallopt");
        }
    }
}

fn is_logging_trace_provider_enabled() -> bool {
    rustutils::android::system_properties::read_bool(
        "debug.profcollectd.enable_logging_trace_provider",
        false,
    )
    .unwrap_or(false)
}

pub fn get_trace_provider() -> Result<Arc<Mutex<dyn TraceProvider + Send>>> {
    if SimpleperfEtmTraceProvider::supported() {
        log::info!("simpleperf_etm trace provider registered.");
        return Ok(Arc::new(Mutex::new(SimpleperfEtmTraceProvider {})));
    }
    if SimpleperfLbrTraceProvider::supported() {
        log::info!("simpleperf_lbr trace provider registered.");
        return Ok(Arc::new(Mutex::new(SimpleperfLbrTraceProvider {})));
    }

    if LoggingTraceProvider::supported()
        && crate::config::is_debuggable()
        && is_logging_trace_provider_enabled()
    {
        log::info!("logging trace provider registered for test mode.");
        return Ok(Arc::new(Mutex::new(LoggingTraceProvider {})));
    }

    Err(anyhow!("No trace provider found for this device."))
}

pub fn get_path(dir: &Path, tag: &str, ext: &str) -> Box<Path> {
    let filename = format!("{}_{}", Utc::now().format("%Y%m%d-%H%M%S"), tag);
    let mut trace_file = PathBuf::from(dir);
    trace_file.push(filename);
    trace_file.set_extension(ext);
    trace_file.into_boxed_path()
}
