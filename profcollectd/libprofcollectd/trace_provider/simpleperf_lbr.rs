//
// Copyright (C) 2023 The Android Open Source Project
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

//! Trace provider backed by Intel LBR, using simpleperf tool.

use crate::config;
use crate::trace_provider::TraceProvider;
use anyhow::Result;
use std::path::{Path, PathBuf};
use std::time::Duration;

use super::simpleperf_common;

static LBR_TRACEFILE_EXTENSION: &str = "lbrtrace";

pub struct SimpleperfLbrTraceProvider {}

impl TraceProvider for SimpleperfLbrTraceProvider {
    fn get_name(&self) -> &'static str {
        "simpleperf_lbr"
    }

    fn is_ready(&self) -> bool {
        true
    }

    fn trace_system(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        binary_filter: &str,
    ) -> Result<PathBuf> {
        // Record LBR data for kernel space only when it's not filtered out by binary_filter.
        // So we can get more LBR data for user space when LBR data for kernel space isn't needed.
        let event_name = if binary_filter.contains("kernel") {
            "BR_INST_RETIRED.NEAR_TAKEN"
        } else {
            "BR_INST_RETIRED.NEAR_TAKEN:u"
        };
        let lbr_sample_period = config::get_lbr_sample_period();
        simpleperf_common::record(
            trace_dir,
            tag,
            LBR_TRACEFILE_EXTENSION,
            event_name,
            sampling_period,
            &["-a", "--binary", binary_filter, "-c", &lbr_sample_period, "-b", "--exclude-perf"],
        )
    }

    fn trace_process(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        processes: &str,
    ) -> Result<PathBuf> {
        let lbr_sample_period = config::get_lbr_sample_period();
        simpleperf_common::record(
            trace_dir,
            tag,
            LBR_TRACEFILE_EXTENSION,
            "BR_INST_RETIRED.NEAR_TAKEN:u",
            sampling_period,
            &["-p", processes, "-c", &lbr_sample_period, "-b"],
        )
    }

    fn process(&self, trace_dir: &Path, profile_dir: &Path, binary_filter: &str) -> Result<()> {
        simpleperf_common::process_trace_files(
            trace_dir,
            profile_dir,
            LBR_TRACEFILE_EXTENSION,
            binary_filter,
            &[],
        )
    }

    fn set_log_file(&self, filename: &Path) {
        simpleperf_common::set_log_file(filename);
    }

    fn reset_log_file(&self) {
        simpleperf_common::reset_log_file();
    }
}

impl SimpleperfLbrTraceProvider {
    pub fn supported() -> bool {
        simpleperf_profcollect::is_lbr_available()
    }
}
