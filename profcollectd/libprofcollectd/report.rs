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

//! Pack profiles into reports.

use anyhow::{Result, anyhow};
use macaddr::MacAddr6;
use std::fs::{self, File, Permissions};
use std::io::{Seek, SeekFrom, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::{Duration, SystemTime};
use uuid::Uuid;
use uuid::v1::{Context, Timestamp};
use zip::CompressionMethod::Deflated;
use zip::ZipWriter;
use zip::write::FileOptions;

use crate::config::Config;
use crate::storage::ProfcollectPaths;

pub const NO_USAGE_SETTING: i32 = -1;

pub static UUID_CONTEXT: Context = Context::new(0);

fn zip_file<W: Write + Seek>(
    zip: &mut ZipWriter<W>,
    path: &Path,
    name: &str,
    options: FileOptions,
) -> Result<()> {
    if !path.exists() {
        return Ok(());
    }
    zip.start_file(name, options)?;
    let mut f = File::open(path)?;
    std::io::copy(&mut f, zip)?;
    Ok(())
}

pub fn pack_report(
    paths: &ProfcollectPaths,
    user_id: u32,
    config: &Config,
    usage_setting: i32,
) -> Result<String> {
    let mut report = paths.report_dir.clone();
    let report_filename = get_report_filename(&config.node_id, Some(user_id))?;
    report.push(&report_filename);
    report.set_extension("zip");

    // Remove the current report file if exists.
    fs::remove_file(&report).ok();

    let report_file = fs::OpenOptions::new().create_new(true).write(true).open(&report)?;

    // Set report file ACL bits to 640, so that uploaders in the group can access it.
    // Who has permission to actually read the file is protected by SELinux policy.
    fs::set_permissions(&report, Permissions::from_mode(0o640))?;

    let options = FileOptions::default().compression_method(Deflated);
    let compressed_bytes_written = Arc::new(AtomicUsize::new(0));
    let counting_writer =
        CountingWriter { inner: report_file, count: compressed_bytes_written.clone() };
    let mut zip = ZipWriter::new(counting_writer);

    let max_size_bytes = (config.max_report_size_mb * 1024 * 1024) as usize;
    // 512 KB headroom protects against file overshoot during appending and leaves
    // sufficient space for the ZIP's Central Directory index written at the end.
    let headroom = 512 * 1024;

    // Calculate the exact limit outside the loop to avoid redundant constant checks.
    // If max_size_bytes is 0 (unlimited), we use usize::MAX.
    let limit =
        if max_size_bytes > 0 { max_size_bytes.saturating_sub(headroom) } else { usize::MAX };

    let filter_oversized = |e: PathBuf| -> Option<(PathBuf, usize)> {
        match std::fs::metadata(&e) {
            Ok(metadata) => {
                let file_size = metadata.len() as usize;
                if file_size >= limit {
                    log::warn!(
                        "Profile {} is larger than the report size limit. Deleting.",
                        e.display()
                    );
                    if let Err(err) = fs::remove_file(&e) {
                        log::error!("Failed to delete oversized profile {}: {}", e.display(), err);
                    }
                    None
                } else {
                    Some((e, file_size))
                }
            }
            Err(err) => {
                log::error!("Failed to read metadata for profile {}: {}", e.display(), err);
                None
            }
        }
    };

    let mut packaged_files = Vec::new();

    let packaging_result = fs::read_dir(&paths.profile_dir)?
        .filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|e| e.is_file())
        .filter_map(filter_oversized)
        .try_for_each(|(e, file_size)| -> Result<()> {
            // Reached the limit for the CURRENT zip
            if compressed_bytes_written.load(Ordering::Relaxed) + file_size >= limit {
                return Err(anyhow!("LimitReached"));
            }

            let filename = e
                .file_name()
                .and_then(|f| f.to_str())
                .ok_or_else(|| anyhow!("Malformed profile path: {}", e.display()))?;
            zip_file(&mut zip, &e, filename, options)?;
            packaged_files.push(e);
            Ok(())
        });

    match packaging_result {
        Ok(_) => {}
        Err(err) if err.to_string() == "LimitReached" => {
            log::info!("Report reached max size limit, stopping package.");
        }
        Err(err) => return Err(err),
    }

    // Abort if no valid profiles were packaged (e.g., all were oversized and deleted)
    if packaged_files.is_empty() {
        log::info!("No profiles to package. Aborting report generation.");
        // Drop the zip writer to release the file handle
        drop(zip);
        // Clean up the empty report file
        fs::remove_file(&report).ok();
        return Err(anyhow!("No valid profiles to package"));
    }

    // Explicitly add config and log files (which are in DE storage).
    let add_explicit_file =
        |zip: &mut ZipWriter<CountingWriter<File>>, path: &Path| -> Result<()> {
            if path.exists() {
                let filename = path
                    .file_name()
                    .and_then(|f| f.to_str())
                    .ok_or_else(|| anyhow!("Malformed path: {}", path.display()))?;
                zip_file(zip, path, filename, options)?;
            }
            Ok(())
        };
    add_explicit_file(&mut zip, &paths.config_file)?;
    add_explicit_file(&mut zip, &paths.log_file)?;

    if usage_setting != NO_USAGE_SETTING {
        zip.start_file("usage_setting.txt", options)?;
        zip.write_all(usage_setting.to_string().as_bytes())?;
        zip.write_all(b"\n")?;
    }
    zip.finish()?;
    // Delete packaged files
    for path in packaged_files {
        fs::remove_file(path)?;
    }

    Ok(report_filename)
}

fn get_report_filename(node_id: &MacAddr6, user_id: Option<u32>) -> Result<String> {
    let since_epoch = SystemTime::now().duration_since(SystemTime::UNIX_EPOCH)?;
    let ts = Timestamp::from_unix(&UUID_CONTEXT, since_epoch.as_secs(), since_epoch.subsec_nanos());
    let uuid = Uuid::new_v1(
        ts,
        node_id.as_bytes().try_into().expect("Invalid number of bytes in V1 UUID"),
    );
    match user_id {
        Some(id) => Ok(format!("{}_{}", uuid, id)),
        None => Ok(uuid.to_string()),
    }
}

/// Get report creation timestamp through its filename (version 1 UUID).
pub fn get_report_ts(filename: &str) -> Result<SystemTime> {
    let uuid_str =
        filename.split('_').next().ok_or_else(|| anyhow!("Invalid filename: {}", filename))?;
    let uuid_ts = Uuid::parse_str(uuid_str)?
        .get_timestamp()
        .ok_or_else(|| anyhow!("filename is not a valid V1 UUID."))?
        .to_unix();
    Ok(SystemTime::UNIX_EPOCH + Duration::new(uuid_ts.0, uuid_ts.1))
}

struct CountingWriter<W: Write> {
    inner: W,
    count: Arc<AtomicUsize>,
}

impl<W: Write> Write for CountingWriter<W> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let res = self.inner.write(buf);
        if let Ok(n) = res {
            self.count.fetch_add(n, Ordering::Relaxed);
        }
        res
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.inner.flush()
    }
}

impl<W: Write + Seek> Seek for CountingWriter<W> {
    fn seek(&mut self, pos: SeekFrom) -> std::io::Result<u64> {
        self.inner.seek(pos)
    }
}

pub fn pack_merged_report(
    report_paths: &[PathBuf],
    output_dir: &Path,
    config: &Config,
    usage_setting: i32,
) -> Result<String> {
    let mut report = PathBuf::from(output_dir);
    let report_filename = get_report_filename(&config.node_id, None)?;
    report.push(&report_filename);
    report.set_extension("zip");

    fs::remove_file(&report).ok();
    let report_file = fs::OpenOptions::new().create_new(true).write(true).open(&report)?;
    // Set report file ACL bits to 644, so that this can be shared to uploaders.
    fs::set_permissions(&report, Permissions::from_mode(0o644))?;

    let options = FileOptions::default().compression_method(Deflated);
    let mut zip = ZipWriter::new(report_file);

    for path in report_paths {
        let filename = path
            .file_name()
            .and_then(|f| f.to_str())
            .ok_or_else(|| anyhow!("Malformed report path: {}", path.display()))?;
        zip_file(&mut zip, path, filename, options)?;
    }

    if usage_setting != NO_USAGE_SETTING {
        zip.start_file("usage_setting.txt", options)?;
        zip.write_all(usage_setting.to_string().as_bytes())?;
        zip.write_all(b"\n")?;
    }
    zip.finish()?;

    Ok(report_filename)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::Config;
    use crate::storage::ProfcollectPaths;
    use macaddr::MacAddr6;
    use rand::Rng;
    use std::fs::{self, File};
    use std::io::Write;
    use std::time::Duration;

    struct TestEnv {
        temp_dir: PathBuf,
        profile_dir: PathBuf,
        report_dir: PathBuf,
        file1_path: PathBuf,
        file2_path: PathBuf,
    }

    impl TestEnv {
        fn new(name: &str, file_size_kb: usize) -> Self {
            let temp_dir = std::env::temp_dir().join(name);
            fs::remove_dir_all(&temp_dir).ok();

            let profile_dir = temp_dir.join("profile");
            let report_dir = temp_dir.join("report");
            fs::create_dir_all(&profile_dir).unwrap();
            fs::create_dir_all(&report_dir).unwrap();

            let file1_path = profile_dir.join("file1.txt");
            let file2_path = profile_dir.join("file2.txt");

            for path in [&file1_path, &file2_path] {
                let mut f = File::create(path).unwrap();
                let mut data = vec![0u8; file_size_kb * 1024];
                rand::thread_rng().fill(&mut data[..]);
                f.write_all(&data).unwrap();
            }

            Self { temp_dir, profile_dir, report_dir, file1_path, file2_path }
        }

        fn try_pack(&self, max_report_size_mb: u64) -> Result<PathBuf> {
            let config = Config {
                version: 1,
                node_id: MacAddr6::nil(),
                build_fingerprint: "test".to_string(),
                collection_interval: Duration::from_secs(600),
                binary_filter: "".to_string(),
                max_trace_limit_mb: 10,
                max_report_size_mb,
                kernel_release: "".to_string(),
            };

            let paths = ProfcollectPaths {
                root_dir: self.temp_dir.clone(),
                trace_dir: self.temp_dir.join("trace"),
                profile_dir: self.profile_dir.clone(),
                report_dir: self.report_dir.clone(),
                config_file: self.profile_dir.join("config.json"),
                log_file: self.profile_dir.join("trace.log"),
                is_ce: false,
            };

            let report_filename = pack_report(&paths, 0, &config, NO_USAGE_SETTING)?;
            Ok(self.report_dir.join(report_filename).with_extension("zip"))
        }

        fn pack(&self, max_report_size_mb: u64) -> PathBuf {
            self.try_pack(max_report_size_mb).unwrap()
        }
    }

    impl Drop for TestEnv {
        fn drop(&mut self) {
            fs::remove_dir_all(&self.temp_dir).ok();
        }
    }

    #[test]
    fn test_pack_report_size_limit() {
        let env = TestEnv::new("profcollect_test_limit", 300);
        let report_path = env.pack(1);
        assert!(report_path.exists());

        let mut remaining_files = 0;
        if env.file1_path.exists() {
            remaining_files += 1;
        }
        if env.file2_path.exists() {
            remaining_files += 1;
        }
        assert_eq!(remaining_files, 1);
    }

    #[test]
    fn test_pack_report_oversized_profile() {
        let env = TestEnv::new("profcollect_test_oversized", 600);
        let result = env.try_pack(1);
        assert!(result.is_err());
        assert_eq!(result.unwrap_err().to_string(), "No valid profiles to package");

        assert!(!env.file1_path.exists());
        assert!(!env.file2_path.exists());
        assert_eq!(fs::read_dir(&env.report_dir).unwrap().count(), 0);
    }

    #[test]
    fn test_pack_report_within_limit() {
        let env = TestEnv::new("profcollect_test_within", 100);
        let report_path = env.pack(1);
        assert!(report_path.exists());

        assert!(!env.file1_path.exists());
        assert!(!env.file2_path.exists());
    }

    #[test]
    fn test_pack_report_unlimited_size() {
        let env = TestEnv::new("profcollect_test_unlimited", 600);
        let report_path = env.pack(0);
        assert!(report_path.exists());

        assert!(!env.file1_path.exists());
        assert!(!env.file2_path.exists());
    }
}
