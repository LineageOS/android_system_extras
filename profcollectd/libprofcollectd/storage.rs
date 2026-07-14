//
// Copyright (C) 2026 The Android Open Source Project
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

//! Profcollect storage layout helpers and cleanup utilities.

use crate::config::Config;
use anyhow::Result;
use std::fs::{self, read_dir, remove_file};
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};

fn remove_files_in_dir<F>(path: &Path, predicate: F)
where
    F: Fn(&std::fs::DirEntry) -> bool,
{
    if let Ok(entries) = read_dir(path) {
        entries.filter_map(|e| e.ok()).filter(|e| e.path().is_file() && predicate(e)).for_each(
            |e| {
                if let Err(err) = remove_file(e.path()) {
                    log::warn!("Failed to remove {}: {}", e.path().display(), err);
                }
            },
        );
    }
}

pub fn clear_data() {
    let legacy = ProfcollectPaths::legacy();
    for dir in [&legacy.trace_dir, &legacy.profile_dir, &legacy.report_dir] {
        remove_files_in_dir(dir, |e| e.path() != legacy.log_file);
    }
}

pub fn check_and_cleanup_root_files() {
    let legacy = ProfcollectPaths::legacy();
    for dir in [&legacy.trace_dir, &legacy.profile_dir, &legacy.report_dir] {
        remove_files_in_dir(dir, |e| e.metadata().is_ok_and(|m| m.uid() == 0));
    }
}

pub struct ProfcollectPaths {
    pub trace_dir: PathBuf,
    pub profile_dir: PathBuf,
    pub report_dir: PathBuf,
    pub config_file: PathBuf,
    pub log_file: PathBuf,
}

impl ProfcollectPaths {
    /// Returns legacy paths under global Device Encrypted (DE) storage (`/data/misc/profcollectd`).
    /// This storage area is accessible before user login and credential unlock at system boot.
    /// Once traces, profiles, and per-user reports transition completely to per-user Credential
    /// Encrypted (CE) storage (`/data/misc_ce/{user}/profcollectd`), global DE directories will no
    /// longer hold general profiles and reports, though global state such as `config.json` and
    /// `trace.log` will continue residing under global DE storage across reboots.
    pub fn legacy() -> Self {
        Self::new("/data/misc/profcollectd")
    }

    pub fn new(base: &str) -> Self {
        let base_path = Path::new(base);
        Self {
            trace_dir: base_path.join("trace"),
            profile_dir: base_path.join("output"),
            report_dir: base_path.join("report"),
            config_file: PathBuf::from("/data/misc/profcollectd/output/config.json"),
            log_file: PathBuf::from("/data/misc/profcollectd/output/trace.log"),
        }
    }
}

/// Run if space usage is under limit.
pub fn check_space_limit(path: &Path, config: &Config) -> Result<bool> {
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
