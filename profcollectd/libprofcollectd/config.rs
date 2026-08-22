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

//! ProfCollect configurations.

use anyhow::Result;
use macaddr::MacAddr6;
use rand::prelude::*;
use rustutils::android::system_properties;
use serde::{Deserialize, Serialize};
use std::error::Error;
use std::process::Command;
use std::str::FromStr;
use std::time::Duration;

const PROFCOLLECT_CONFIG_NAMESPACE: &str = "profcollect_native_boot";
const PROFCOLLECT_NODE_ID_PROPERTY: &str = "persist.profcollectd.node_id";

const DEFAULT_BINARY_FILTER: &str = "(^/(system|apex/.+|vendor)/(bin|lib64)/.+)|\
    (^/data/app/.+\\.so$)|kernel.kallsyms|(^/system/framework/arm64/.+\\.oat$)";
pub const REPORT_RETENTION_SECS: u64 = 14 * 24 * 60 * 60; // 14 days.

/// Dynamic configs, stored in config.json.
#[derive(Clone, PartialEq, Eq, Serialize, Deserialize, Debug)]
pub struct Config {
    /// Version of config file scheme, always equals to 1.
    pub(crate) version: u32,
    /// Application specific node ID.
    pub node_id: MacAddr6,
    /// Device build fingerprint.
    pub build_fingerprint: String,
    /// Interval between collections.
    pub collection_interval: Duration,
    /// An optional filter to limit which binaries to or not to profile.
    pub binary_filter: String,
    /// Maximum size of the trace directory.
    pub max_trace_limit_mb: u64,
    /// Maximum size of the report in MB, where 0 means unlimited.
    pub max_report_size_mb: u64,
    /// The kernel release version
    pub kernel_release: String,
}

impl Config {
    pub fn from_env() -> Result<Self> {
        Ok(Config {
            version: 1,
            node_id: get_or_initialise_node_id()?,
            build_fingerprint: get_build_fingerprint()?,
            collection_interval: Duration::from_secs(get_device_config(
                "collection_interval",
                600,
            )?),
            binary_filter: get_device_config("binary_filter", DEFAULT_BINARY_FILTER.to_string())?,
            max_trace_limit_mb: get_device_config("max_trace_limit_mb", 768)?,
            max_report_size_mb: get_device_config("max_report_size_mb", 0)?,
            kernel_release: get_kernel_release(),
        })
    }
}

impl std::fmt::Display for Config {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "{}", serde_json::to_string(self).expect("Failed to deserialise configuration."))
    }
}

impl FromStr for Config {
    type Err = serde_json::Error;
    fn from_str(s: &str) -> Result<Self, Self::Err> {
        serde_json::from_str::<Config>(s)
    }
}

fn get_or_initialise_node_id() -> Result<MacAddr6> {
    let mut node_id = get_property(PROFCOLLECT_NODE_ID_PROPERTY, MacAddr6::nil())?;
    if node_id.is_nil() {
        node_id = generate_random_node_id();
        set_property(PROFCOLLECT_NODE_ID_PROPERTY, node_id)?;
    }

    Ok(node_id)
}

fn get_build_fingerprint() -> Result<String> {
    get_property("ro.build.fingerprint", "unknown".to_string())
}

pub fn get_device_config<T>(key: &str, default_value: T) -> Result<T>
where
    T: FromStr + ToString,
    T::Err: Error + Send + Sync + 'static,
{
    let default_value = default_value.to_string();
    let config =
        flags_rust::GetServerConfigurableFlag(PROFCOLLECT_CONFIG_NAMESPACE, key, &default_value);
    Ok(T::from_str(&config)?)
}

pub fn get_sampling_period() -> Duration {
    let default_period = 1500;
    Duration::from_millis(
        get_device_config("sampling_period", default_period).unwrap_or(default_period),
    )
}

pub fn get_lbr_sample_period() -> String {
    // Use a prime value to make sure that there are no weird interactions with e.g. short loops.
    let default_period = 500009u64;
    get_device_config("lbr_sample_period", default_period).unwrap_or(default_period).to_string()
}

fn get_property<T>(key: &str, default_value: T) -> Result<T>
where
    T: FromStr + ToString,
    T::Err: Error + Send + Sync + 'static,
{
    let default_value = default_value.to_string();
    let value = system_properties::read(key).unwrap_or(None).unwrap_or(default_value);
    Ok(T::from_str(&value)?)
}

fn set_property<T>(key: &str, value: T) -> Result<()>
where
    T: ToString,
{
    let value = value.to_string();
    Ok(system_properties::write(key, &value)?)
}

fn generate_random_node_id() -> MacAddr6 {
    let mut node_id = rand::rng().random::<[u8; 6]>();
    node_id[0] |= 0x1;
    MacAddr6::from(node_id)
}

fn get_kernel_release() -> String {
    match Command::new("uname").args(["-r"]).output() {
        Ok(output) if output.status.success() => {
            String::from_utf8_lossy(&output.stdout).trim().to_string()
        }
        _ => String::new(),
    }
}

/// Returns true if the device is running a debuggable build (e.g. userdebug or eng).
/// On user builds, this always returns false.
/// On debuggable builds, `debug.profcollectd.test_non_debuggable` can be set to "1" or "true"
/// to simulate a non-debuggable build for testing purposes only.
pub fn is_debuggable() -> bool {
    system_properties::read_bool("ro.debuggable", false).unwrap_or(false)
        && !system_properties::read_bool("debug.profcollectd.test_non_debuggable", false)
            .unwrap_or(false)
}

#[cfg(test)]
mod tests {
    use super::*;

    struct PropertyGuard<'a> {
        name: &'a str,
        initial_value: String,
    }

    impl<'a> PropertyGuard<'a> {
        fn new(name: &'a str) -> Self {
            let initial_value =
                system_properties::read(name).unwrap_or_default().unwrap_or_default();
            Self { name, initial_value }
        }
    }

    impl<'a> Drop for PropertyGuard<'a> {
        fn drop(&mut self) {
            let _ = system_properties::write(self.name, &self.initial_value);
        }
    }

    #[test]
    fn test_get_lbr_sample_period() {
        let property_name = "persist.device_config.profcollect_native_boot.lbr_sample_period";
        let _guard = PropertyGuard::new(property_name);

        if system_properties::write(property_name, "100003").is_ok() {
            assert_eq!(get_lbr_sample_period(), "100003");
        }
    }

    #[test]
    fn test_is_debuggable() {
        let property_name = "debug.profcollectd.test_non_debuggable";
        let _guard = PropertyGuard::new(property_name);
        let _ = system_properties::write(property_name, "");
        let default_val = is_debuggable();

        if system_properties::write(property_name, "1").is_ok() {
            assert!(!is_debuggable());
            let _ = system_properties::write(property_name, "true");
            assert!(!is_debuggable());
            let _ = system_properties::write(property_name, "0");
            assert_eq!(is_debuggable(), default_val);
        }
    }
}
