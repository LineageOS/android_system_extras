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

//! Common functionality shared across simpleperf trace providers.

use anyhow::{Result, anyhow};
use nix::libc::{_SC_PAGESIZE, sysconf};
use std::fs::{File, read_dir, remove_file};
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::time::Duration;

use crate::config;
use crate::trace_provider::{self, prune_memory};

const PROFILE_EXTENSION: &str = "data";

struct BufferConfig {
    user_buffer_size: u64, // Bytes
    aux_buffer_size: u64,  // Bytes
    mmap_pages: u64,       // Page count
}

/// Helper to get system page size safely (defaults to 4096 on failure)
fn get_system_page_size() -> u64 {
    // SAFETY: `sysconf` is safe to call with `_SC_PAGESIZE`.
    unsafe {
        let val = sysconf(_SC_PAGESIZE);
        if val > 0 {
            val as u64
        } else {
            4096 // Fallback standard 4KB
        }
    }
}

/// Helper to calculate pages needed to hit a target byte size.
/// Ensures the result is at least 1 page, and that target_bytes is a multiple of page_size.
fn pages_for_bytes(target_bytes: u64, page_size: u64) -> u64 {
    assert_eq!(
        target_bytes % page_size,
        0,
        "target_bytes ({}) must be a multiple of page_size ({})",
        target_bytes,
        page_size
    );
    let pages = target_bytes / page_size;
    if pages == 0 { 1 } else { pages }
}

fn get_mem_available_kb() -> Result<u64, std::io::Error> {
    let path = Path::new("/proc/meminfo");
    let file = File::open(path)?;
    let reader = BufReader::new(file);

    for line in reader.lines() {
        let line = line?;
        if line.starts_with("MemAvailable:") {
            let parts: Vec<&str> = line.split_whitespace().collect();
            if parts.len() >= 2 {
                if let Ok(val) = parts[1].parse::<u64>() {
                    return Ok(val);
                }
            }
        }
    }
    Ok(0)
}

fn get_memory_adaptive_buffer_config() -> Result<BufferConfig> {
    // 1. Get System Stats
    let page_size = get_system_page_size();
    let mem_available_mb = get_mem_available_kb().unwrap_or(0) / 1024;
    let mem_available_mb =
        config::get_device_config("mem_available_mb", mem_available_mb).unwrap_or(mem_available_mb);

    // 2. Apply Tier Logic
    // Memory tiering for buffer configuration (assuming 6 CPUs (middle and big cores on Pixel 10)
    // for estimation):
    // TIER 0: SKIP (< 256MB). Not enough memory.
    // TIER 1: Survival (256MB - 511MB). User buffer: 8MB, Aux buffer: 0.5MB. Mmap buffer: 0.25MB.
    //         Total 8+0.75*cpus = 12.5MB.
    // TIER 2: Low (512MB - 1023MB). User buffer: 16MB, Aux buffer: 1MB. Mmap buffer: 0.25MB.
    //         Total 16+1.25*cpus = 23.5MB.
    // TIER 3: Medium (1GB - 2GB). User buffer: 64MB, Aux buffer: 2MB. Mmap buffer: 0.5MB.
    //         Total 64+2.5*cpus = 79MB.
    // TIER 4: High (2GB - 3GB). User buffer: 128MB, Aux buffer: 4MB. Mmap buffer: 1MB.
    //         Total 128+5*cpus=158MB.
    // TIER 5: Max (> 3GB). User buffer: 256MB, Aux buffer: 4MB. Mmap buffer: 4MB.
    //         Total 256+8*cpus=304MB.
    const KB: u64 = 1024;
    const MB: u64 = 1024 * KB;
    let (user, aux, mmap_target) = match mem_available_mb {
        0..=255 => {
            return Err(anyhow!(
                "Available memory ({} MB) is below minimum required (256 MB)",
                mem_available_mb
            ));
        }
        256..=511 => (8 * MB, 512 * KB, 256 * KB),
        512..=1023 => (16 * MB, MB, 256 * KB),
        1024..=2047 => (64 * MB, 2 * MB, 512 * KB),
        2048..=3071 => (128 * MB, 4 * MB, MB),
        _ => (256 * MB, 4 * MB, 4 * MB),
    };

    Ok(BufferConfig {
        user_buffer_size: user,
        aux_buffer_size: aux,
        mmap_pages: pages_for_bytes(mmap_target, page_size),
    })
}

pub fn record(
    trace_dir: &Path,
    tag: &str,
    trace_extension: &str,
    event_name: &str,
    sampling_period: &Duration,
    flags: &[&str],
) -> Result<PathBuf> {
    let trace_file = trace_provider::get_path(trace_dir, tag, trace_extension);
    let trace_file_str = trace_file.to_string_lossy();
    let duration = sampling_period.as_secs_f64().to_string();
    let buffer_config = get_memory_adaptive_buffer_config()?;
    let user_buffer_size_str = buffer_config.user_buffer_size.to_string();
    let aux_buffer_size_str = buffer_config.aux_buffer_size.to_string();
    let mmap_pages_str = buffer_config.mmap_pages.to_string();

    let mut args = vec![
        "-e",
        event_name,
        "--duration",
        &duration,
        "--no-dump-symbols",
        "--no-dump-kernel-symbols",
        "--no-dump-build-id",
        "--record-app-uid",
        "--user-buffer-size",
        &user_buffer_size_str,
        // Simpleperf ignores --aux-buffer-size when AUX trace events (like ETM) are not sampled.
        // We share buffer options across trace providers for ease of maintenance.
        "--aux-buffer-size",
        &aux_buffer_size_str,
        "-m",
        &mmap_pages_str,
        "-o",
        &trace_file_str,
        "--restricted-env",
    ];
    args.extend_from_slice(flags);
    simpleperf_profcollect::run_record_cmd(&args);
    Ok(trace_file.into_path_buf())
}

pub fn process_trace_files(
    trace_dir: &Path,
    profile_dir: &Path,
    trace_extension: &str,
    binary_filter: &str,
    extra_inject_args: &[&str],
) -> Result<()> {
    let is_matching_extension =
        |file: &PathBuf| file.extension().and_then(|f| f.to_str()) == Some(trace_extension);

    let process_trace_file = |trace_file: PathBuf| -> Result<()> {
        let mut profile_file = PathBuf::from(profile_dir);
        profile_file.push(
            trace_file
                .file_name()
                .ok_or_else(|| anyhow!("Malformed trace path: {}", trace_file.display()))?,
        );
        profile_file.set_extension(PROFILE_EXTENSION);

        let trace_file_str = trace_file.to_string_lossy();
        let profile_file_str = profile_file.to_string_lossy();
        let mut args: Vec<&str> = vec![
            "-i",
            &trace_file_str,
            "-o",
            &profile_file_str,
            "--output",
            "branch-list",
            "--binary",
            binary_filter,
            "--add-version-code",
        ];
        // On user builds, only collect profiles from profileable apps.
        if !config::is_debuggable() {
            args.push("--only-profileable-app");
        }
        args.extend_from_slice(extra_inject_args);
        simpleperf_profcollect::run_inject_cmd(&args);
        remove_file(&trace_file)?;
        Ok(())
    };

    read_dir(trace_dir)?
        .filter_map(|e| e.ok())
        .map(|e| e.path())
        .filter(|e| e.is_file())
        .filter(is_matching_extension)
        .try_for_each(process_trace_file)?;

    prune_memory();
    Ok(())
}

pub fn set_log_file(filename: &Path) {
    simpleperf_profcollect::set_log_file(filename);
}

pub fn reset_log_file() {
    simpleperf_profcollect::reset_log_file();
}
