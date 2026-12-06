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

//! Trace provider backed by ARM Coresight ETM, using simpleperf tool.

use crate::trace_provider::TraceProvider;
use anyhow::Result;
use std::path::{Path, PathBuf};
use std::time::Duration;

use super::simpleperf_common;

static ETM_TRACEFILE_EXTENSION: &str = "etmtrace";

pub struct SimpleperfEtmTraceProvider {}

impl TraceProvider for SimpleperfEtmTraceProvider {
    fn get_name(&self) -> &'static str {
        "simpleperf_etm"
    }

    fn is_ready(&self) -> bool {
        simpleperf_profcollect::is_etm_ready()
    }

    fn trace_system(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        binary_filter: &str,
    ) -> Result<PathBuf> {
        // Record ETM data for kernel space only when it's not filtered out by binary_filter.
        // So we can get more ETM data for user space when ETM data for kernel space isn't needed.
        let event_name = if binary_filter.contains("kernel") { "cs-etm" } else { "cs-etm:u" };
        simpleperf_common::record(
            trace_dir,
            tag,
            ETM_TRACEFILE_EXTENSION,
            event_name,
            sampling_period,
            &["-a", "--binary", binary_filter, "-z"],
        )
    }

    fn trace_process(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        processes: &str,
    ) -> Result<PathBuf> {
        simpleperf_common::record(
            trace_dir,
            tag,
            ETM_TRACEFILE_EXTENSION,
            "cs-etm:u",
            sampling_period,
            &["-p", processes, "-z"],
        )
    }

    fn process(&self, trace_dir: &Path, profile_dir: &Path, binary_filter: &str) -> Result<()> {
        simpleperf_common::process_trace_files(
            trace_dir,
            profile_dir,
            ETM_TRACEFILE_EXTENSION,
            binary_filter,
            &["--exclude-perf"],
        )
    }

    fn set_log_file(&self, filename: &Path) {
        simpleperf_common::set_log_file(filename);
    }

    fn reset_log_file(&self) {
        simpleperf_common::reset_log_file();
    }
}

impl SimpleperfEtmTraceProvider {
    pub fn supported() -> bool {
        simpleperf_profcollect::is_etm_available(!crate::config::is_debuggable())
    }
}
