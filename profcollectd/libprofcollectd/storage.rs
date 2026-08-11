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
use anyhow::{Result, anyhow};
use nix::libc;
use std::fs::{self, read_dir, remove_file};
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::time::SystemTime;

use crate::config::REPORT_RETENTION_SECS;

fn remove_files_in_dir<F>(path: &Path, predicate: F)
where
    F: Fn(&std::fs::DirEntry) -> bool,
{
    match read_dir(path) {
        Ok(entries) => {
            entries
                .filter_map(|e| e.ok())
                .filter(|e| e.file_type().map(|t| t.is_file()).unwrap_or(false) && predicate(e))
                .for_each(|e| {
                    let file_path = e.path();
                    if let Err(err) = remove_file(&file_path) {
                        log::warn!("Failed to remove file {}: {:?}", file_path.display(), err);
                    }
                });
        }
        Err(err) if err.kind() == std::io::ErrorKind::NotFound => {}
        Err(err) => {
            log::warn!("Failed to read directory {}: {:?}", path.display(), err);
        }
    }
}

/// Clear all profcollect data from legacy DE storage (except for log file) and scan all
/// `/data/misc_ce/{user}/profcollectd` directories to clean user CE storage.
/// Note: This function can only be used by `profcollectctl` when running as root.
pub fn clear_all_data() {
    let legacy = ProfcollectPaths::legacy();
    for dir in [&legacy.trace_dir, &legacy.profile_dir, &legacy.report_dir] {
        remove_files_in_dir(dir, |e| e.path() != legacy.log_file);
    }

    let Ok(entries) = fs::read_dir("/data/misc_ce") else {
        return;
    };

    for entry in entries.filter_map(|e| e.ok()) {
        let user_dir = entry.path();
        if !user_dir.is_dir() {
            continue;
        }
        let Some(user_id_str) = user_dir.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let Ok(user_id) = user_id_str.parse::<u32>() else {
            continue;
        };

        let ce_paths = ProfcollectPaths::ce(user_id);
        if !ce_paths.check_available() {
            continue;
        }
        for dir in [
            &ce_paths.trace_dir,
            &ce_paths.profile_dir,
            &ce_paths.report_dir,
            &ce_paths.app_trace_dir,
            &ce_paths.app_profile_dir,
        ] {
            remove_files_in_dir(dir, |_| true);
        }
    }
}

pub fn cleanup_old_user_data(paths: &ProfcollectPaths) {
    let is_expired = |entry: &std::fs::DirEntry| -> bool {
        entry.metadata().and_then(|m| m.modified()).is_ok_and(|ts| {
            SystemTime::now().duration_since(ts).is_ok_and(|d| d.as_secs() > REPORT_RETENTION_SECS)
        })
    };
    for dir in [
        &paths.trace_dir,
        &paths.profile_dir,
        &paths.report_dir,
        &paths.app_trace_dir,
        &paths.app_profile_dir,
    ] {
        remove_files_in_dir(dir, |e| {
            e.path() != paths.config_file && e.path() != paths.log_file && is_expired(e)
        });
    }
}

pub fn check_and_cleanup_root_files() {
    let legacy = ProfcollectPaths::legacy();
    for dir in [&legacy.trace_dir, &legacy.profile_dir, &legacy.report_dir] {
        remove_files_in_dir(dir, |e| e.metadata().is_ok_and(|m| m.uid() == 0));
    }
}

pub struct ProfcollectPaths {
    pub root_dir: PathBuf,
    pub trace_dir: PathBuf,
    pub profile_dir: PathBuf,
    pub report_dir: PathBuf,
    pub app_trace_dir: PathBuf,
    pub app_profile_dir: PathBuf,
    // Configuration file, always stored in legacy DE storage.
    pub config_file: PathBuf,
    // Log file, always stored in legacy DE storage.
    pub log_file: PathBuf,
    pub is_ce: bool,
}

impl ProfcollectPaths {
    fn new(base: &str, is_ce: bool) -> Self {
        let base_path = Path::new(base);
        Self {
            root_dir: base_path.to_path_buf(),
            trace_dir: base_path.join("trace"),
            profile_dir: base_path.join("output"),
            report_dir: base_path.join("report"),
            app_trace_dir: base_path.join("app_trace"),
            app_profile_dir: base_path.join("app_output"),
            config_file: PathBuf::from("/data/misc/profcollectd/output/config.json"),
            log_file: PathBuf::from("/data/misc/profcollectd/output/trace.log"),
            is_ce,
        }
    }

    pub fn ce(user_id: u32) -> Self {
        Self::new(&format!("/data/misc_ce/{}/profcollectd", user_id), true)
    }

    /// Returns legacy paths under global Device Encrypted (DE) storage (`/data/misc/profcollectd`).
    /// This storage area is accessible before user login and credential unlock at system boot.
    /// Once traces, profiles, and per-user reports transition completely to per-user Credential
    /// Encrypted (CE) storage (`/data/misc_ce/{user}/profcollectd`), global DE directories will no
    /// longer hold general profiles and reports, though global state such as `config.json` and
    /// `trace.log` will continue residing under global DE storage across reboots.
    pub fn legacy() -> Self {
        Self::new("/data/misc/profcollectd", false)
    }

    pub fn check_available(&self) -> bool {
        if !self.is_ce {
            return true;
        }
        match fs::metadata(&self.root_dir) {
            Ok(_) => true,
            Err(e) => {
                if e.raw_os_error() == Some(libc::ENOKEY) {
                    log::debug!("User CE storage {} is locked, skipping.", self.root_dir.display());
                } else {
                    log::debug!("User CE storage {} unavailable: {}", self.root_dir.display(), e);
                }
                false
            }
        }
    }

    pub fn ensure_subdirs(&self) -> Result<()> {
        if !self.root_dir.is_dir() {
            let msg = format!("Root directory {} does not exist", self.root_dir.display());
            log::error!("{}", msg);
            return Err(anyhow!(msg));
        }
        use std::os::unix::fs::PermissionsExt;
        const PERM_MODE_MASK: u32 = 0o7777;
        const TRACE_DIR_MODE: u32 = 0o770;
        const PROFILE_REPORT_DIR_MODE: u32 = 0o2770;

        let ensure_dir = |dir: &Path, mode: u32| -> Result<()> {
            if let Ok(metadata) = fs::metadata(dir) {
                if metadata.is_dir() && (metadata.permissions().mode() & PERM_MODE_MASK) == mode {
                    return Ok(());
                }
            }
            fs::create_dir_all(dir)?;
            fs::set_permissions(dir, fs::Permissions::from_mode(mode))?;
            Ok(())
        };

        ensure_dir(&self.trace_dir, TRACE_DIR_MODE)?;
        ensure_dir(&self.app_trace_dir, TRACE_DIR_MODE)?;
        for dir in [&self.profile_dir, &self.report_dir, &self.app_profile_dir] {
            ensure_dir(dir, PROFILE_REPORT_DIR_MODE)?;
        }
        Ok(())
    }
}

/// Run if trace space usage across system and app trace directories is under limit.
pub fn check_space_limit(paths: &ProfcollectPaths, config: &Config) -> Result<bool> {
    // Returns the size of a directory, non-recursive.
    let dir_size = |path: &Path| -> Result<u64> {
        match fs::read_dir(path) {
            Ok(mut entries) => entries.try_fold(0, |acc, file| {
                let metadata = file?.metadata()?;
                let size = if metadata.is_file() { metadata.len() } else { 0 };
                Ok(acc + size)
            }),
            Err(err) if err.kind() == std::io::ErrorKind::NotFound => Ok(0),
            Err(err) => Err(err.into()),
        }
    };

    let total_size = dir_size(&paths.trace_dir)? + dir_size(&paths.app_trace_dir)?;
    if total_size > config.max_trace_limit_mb * 1024 * 1024 {
        log::error!("trace storage exhausted.");
        return Ok(false);
    }
    Ok(true)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn create_test_paths(temp_dir: &Path, is_ce: bool) -> ProfcollectPaths {
        ProfcollectPaths::new(temp_dir.to_str().unwrap(), is_ce)
    }

    fn get_test_config(max_trace_limit_mb: u64) -> Config {
        Config {
            version: 1,
            node_id: macaddr::MacAddr6::nil(),
            build_fingerprint: "test".to_string(),
            collection_interval: std::time::Duration::from_secs(600),
            binary_filter: "".to_string(),
            max_trace_limit_mb,
            max_report_size_mb: 0,
            kernel_release: "".to_string(),
        }
    }

    #[test]
    fn test_check_space_limit_within() {
        let temp_dir = std::env::temp_dir().join("profcollect_test_storage_space_limit_within");
        let _ = fs::remove_dir_all(&temp_dir);
        fs::create_dir_all(&temp_dir).unwrap();

        let paths = create_test_paths(&temp_dir, false);
        fs::create_dir_all(&paths.trace_dir).unwrap();
        fs::create_dir_all(&paths.app_trace_dir).unwrap();

        let config = get_test_config(1); // 1 MB limit

        // Write 400KB in trace_dir and 400KB in app_trace_dir (800KB total < 1MB)
        fs::File::create(paths.trace_dir.join("trace1.etmtrace"))
            .unwrap()
            .set_len(400 * 1024)
            .unwrap();
        fs::File::create(paths.app_trace_dir.join("trace2.etmtrace"))
            .unwrap()
            .set_len(400 * 1024)
            .unwrap();

        let under_limit = check_space_limit(&paths, &config).unwrap();
        assert!(under_limit);

        let _ = fs::remove_dir_all(&temp_dir);
    }

    #[test]
    fn test_check_space_limit_exceeded() {
        let temp_dir = std::env::temp_dir().join("profcollect_test_storage_space_limit_exceeded");
        let _ = fs::remove_dir_all(&temp_dir);
        fs::create_dir_all(&temp_dir).unwrap();

        let paths = create_test_paths(&temp_dir, false);
        fs::create_dir_all(&paths.trace_dir).unwrap();
        fs::create_dir_all(&paths.app_trace_dir).unwrap();

        let config = get_test_config(1); // 1 MB limit

        // Write 600KB in trace_dir and 600KB in app_trace_dir (1200KB total > 1MB)
        fs::File::create(paths.trace_dir.join("trace1.etmtrace"))
            .unwrap()
            .set_len(600 * 1024)
            .unwrap();
        fs::File::create(paths.app_trace_dir.join("trace2.etmtrace"))
            .unwrap()
            .set_len(600 * 1024)
            .unwrap();

        let over_limit = check_space_limit(&paths, &config).unwrap();
        assert!(!over_limit);

        let _ = fs::remove_dir_all(&temp_dir);
    }

    #[test]
    fn test_check_space_limit_missing_dirs() {
        let temp_dir = std::env::temp_dir().join("profcollect_test_storage_missing_dirs");
        let _ = fs::remove_dir_all(&temp_dir);

        let paths = create_test_paths(&temp_dir, false);
        let config = get_test_config(1);

        assert!(check_space_limit(&paths, &config).unwrap());
    }
}
