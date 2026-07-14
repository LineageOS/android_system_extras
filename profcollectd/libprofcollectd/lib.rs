//
// Copyright (C) 2020 The Android Open Source Project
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

//! ProfCollect Binder client interface.

mod config;
mod device_config;
mod report;
mod scheduler;
mod service;
mod storage;
mod trace_provider;

pub use device_config::write_config_to_properties;

use anyhow::{Context, Result};
use profcollectd_aidl_interface::aidl::com::android::server::profcollect::IProfCollectd::{
    self, BnProfCollectd,
};
use profcollectd_aidl_interface::binder::{self, BinderFeatures};
use service::ProfcollectdBinderService;

const PROFCOLLECTD_SERVICE_NAME: &str = "profcollectd";

/// Initialize profcollectd service.
pub fn init_service() -> Result<()> {
    binder::ProcessState::start_thread_pool();

    storage::check_and_cleanup_root_files();
    let profcollect_binder_service = ProfcollectdBinderService::new()?;
    binder::add_service(
        PROFCOLLECTD_SERVICE_NAME,
        BnProfCollectd::new_binder(profcollect_binder_service, BinderFeatures::default())
            .as_binder(),
    )
    .context("Failed to register service.")?;

    binder::ProcessState::join_thread_pool();
    Ok(())
}

fn get_profcollectd_service() -> Result<binder::Strong<dyn IProfCollectd::IProfCollectd>> {
    binder::wait_for_interface(PROFCOLLECTD_SERVICE_NAME)
        .context("Failed to get profcollectd binder service, is profcollectd running?")
}

/// Immediately schedule a one-off trace.
pub fn trace_system(tag: &str, user_id: i32, duration_ms: i32) -> Result<()> {
    get_profcollectd_service()?.trace_system(tag, user_id, duration_ms)?;
    Ok(())
}

/// Immediately schedule a one-off app trace.
pub fn trace_app(tag: &str, package_name: &str, user_id: i32, duration_ms: i32) -> Result<()> {
    get_profcollectd_service()?.trace_app(tag, package_name, user_id, duration_ms)?;
    Ok(())
}

/// Process traces.
pub fn process(user_ids: &[i32]) -> Result<()> {
    get_profcollectd_service()?.process(user_ids)?;
    Ok(())
}

/// Process traces and report profile.
pub fn report(user_ids: &[i32]) -> Result<String> {
    Ok(get_profcollectd_service()?.report(report::NO_USAGE_SETTING, user_ids)?)
}

/// Clear all local data.
pub fn reset() {
    storage::clear_all_data();
}

/// Inits logging for Android
pub fn init_logging() {
    android_logger::init_once(
        android_logger::Config::default()
            .with_tag("profcollectd")
            .with_max_level(log::LevelFilter::Info)
            .with_log_buffer(android_logger::LogId::System),
    );
}
