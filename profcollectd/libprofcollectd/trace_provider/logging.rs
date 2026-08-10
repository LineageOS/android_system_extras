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

//! Logging trace provider for development and testing purposes.

use anyhow::{Context, Result};
use std::fs::{File, read_dir, remove_file, write};
use std::path::{Path, PathBuf};
use std::time::Duration;
use trace_provider::TraceProvider;

use crate::trace_provider;

static LOGGING_TRACEFILE_EXTENSION: &str = "loggingtrace";

pub struct LoggingTraceProvider {}

impl TraceProvider for LoggingTraceProvider {
    fn get_name(&self) -> &'static str {
        "logging"
    }

    fn is_ready(&self) -> bool {
        true
    }

    fn trace_system(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        _binary_filter: &str,
    ) -> Result<PathBuf> {
        let trace_file = trace_provider::get_path(trace_dir, tag, LOGGING_TRACEFILE_EXTENSION);

        log::info!(
            "Trace event triggered, tag {}, sampling for {}ms, saving to {}",
            tag,
            sampling_period.as_millis(),
            trace_file.display()
        );
        write(&trace_file, b"logging_trace_content")
            .with_context(|| format!("Failed to write trace file {:?}", trace_file))?;
        Ok(trace_file.into_path_buf())
    }

    fn trace_process(
        &self,
        trace_dir: &Path,
        tag: &str,
        sampling_period: &Duration,
        processes: &str,
    ) -> Result<PathBuf> {
        let trace_file = trace_provider::get_path(trace_dir, tag, LOGGING_TRACEFILE_EXTENSION);

        log::info!(
            "Trace event triggered, tag {}, processes {}, sampling for {}ms, saving to {}",
            tag,
            processes,
            sampling_period.as_millis(),
            trace_file.display()
        );
        write(&trace_file, b"logging_trace_content")
            .with_context(|| format!("Failed to write trace file {:?}", trace_file))?;
        Ok(trace_file.into_path_buf())
    }

    fn process(&self, trace_dir: &Path, profile_dir: &Path, _binary_filter: &str) -> Result<()> {
        log::info!("Process event triggered");

        let is_matching_extension = |file: &PathBuf| {
            file.extension().and_then(|f| f.to_str()) == Some(LOGGING_TRACEFILE_EXTENSION)
        };

        let process_trace_file = |trace_file: PathBuf| -> Result<()> {
            let stem = trace_file
                .file_stem()
                .ok_or_else(|| anyhow::anyhow!("Malformed trace path: {}", trace_file.display()))?;
            let profile_path = profile_dir.join(format!("{}.data", stem.to_string_lossy()));

            File::create(&profile_path)
                .with_context(|| format!("Failed to create profile file {profile_path:?}"))?;
            remove_file(&trace_file)
                .with_context(|| format!("Failed to remove trace file {trace_file:?}"))?;
            Ok(())
        };

        read_dir(trace_dir)?
            .filter_map(|e| e.ok())
            .map(|e| e.path())
            .filter(|e| e.is_file())
            .filter(is_matching_extension)
            .try_for_each(process_trace_file)?;

        Ok(())
    }

    fn set_log_file(&self, filename: &Path) {
        if let Err(e) = File::create(filename) {
            log::warn!("Failed to create log file {:?}: {}", filename, e);
        }
    }
    fn reset_log_file(&self) {}
}

impl LoggingTraceProvider {
    pub fn supported() -> bool {
        true
    }
}
