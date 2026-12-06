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

//! ProfCollect Binder service implementation.

use anyhow::{Context, Error, Result, anyhow};
use binder::Result as BinderResult;
use binder::{SpIBinder, Status};
use profcollectd_aidl_interface::aidl::com::android::server::profcollect::IProfCollectd::IProfCollectd;
use profcollectd_aidl_interface::aidl::com::android::server::profcollect::IProviderStatusCallback::IProviderStatusCallback;
use std::ffi::CString;
use std::fs::{read_to_string, remove_file, write};
use std::str::FromStr;
use std::sync::{Mutex, MutexGuard};

use crate::config::{Config, is_debuggable};
use crate::report::{pack_merged_report, pack_report};
use crate::scheduler::Scheduler;
use crate::storage::{ProfcollectPaths, cleanup_old_user_data};

pub fn err_to_binder_status(msg: Error) -> Status {
    let msg = format!("{msg:#?}");
    let msg = CString::new(msg).expect("Failed to convert to CString");
    Status::new_service_specific_error(1, Some(&msg))
}

pub struct ProfcollectdBinderService {
    lock: Mutex<Lock>,
}

struct Lock {
    config: Config,
    scheduler: Scheduler,
}

impl binder::Interface for ProfcollectdBinderService {}

impl IProfCollectd for ProfcollectdBinderService {
    fn trace_system(&self, tag: &str, user_id: i32, duration_ms: i32) -> BinderResult<String> {
        let Some(paths) = get_user_paths(user_id, "trace_system").map_err(err_to_binder_status)?
        else {
            return Err(Status::new_service_specific_error(
                1,
                Some(c"User storage is unavailable"),
            ));
        };

        let lock = &mut *self.lock();
        let path = lock
            .scheduler
            .trace_system(&lock.config, &paths, tag, duration_ms)
            .context("Failed to perform system-wide trace.")
            .map_err(err_to_binder_status)?;
        Ok(path.to_string_lossy().into_owned())
    }
    fn trace_process(
        &self,
        tag: &str,
        process: &str,
        user_id: i32,
        duration_ms: i32,
    ) -> BinderResult<String> {
        let Some(paths) = get_user_paths(user_id, "trace_process").map_err(err_to_binder_status)?
        else {
            return Err(Status::new_service_specific_error(
                1,
                Some(c"User storage is unavailable"),
            ));
        };

        let lock = &mut *self.lock();
        let path = lock
            .scheduler
            .trace_process(&lock.config, &paths, tag, process, duration_ms)
            .context("Failed to perform process trace.")
            .map_err(err_to_binder_status)?;
        Ok(path.to_string_lossy().into_owned())
    }
    fn trace_app(
        &self,
        tag: &str,
        app_package_name: &str,
        user_id: i32,
        duration_ms: i32,
    ) -> BinderResult<String> {
        let Some(paths) = get_user_paths(user_id, "trace_app").map_err(err_to_binder_status)?
        else {
            return Err(Status::new_service_specific_error(
                1,
                Some(c"User storage is unavailable"),
            ));
        };

        let lock = &mut *self.lock();
        let path = lock
            .scheduler
            .trace_app(&lock.config, &paths, tag, app_package_name, user_id, duration_ms)
            .context("Failed to perform app trace.")
            .map_err(err_to_binder_status)?;
        Ok(path.to_string_lossy().into_owned())
    }
    fn process(&self, user_ids: &[i32]) -> BinderResult<()> {
        log::info!("Binder process() called for users {:?}", user_ids);
        let lock = &mut *self.lock();
        for &user_id in user_ids {
            match get_user_paths(user_id, "process") {
                Ok(Some(paths)) => {
                    cleanup_old_user_data(&paths);
                    let profile_dirs = [
                        (&paths.trace_dir, &paths.profile_dir, "system"),
                        (&paths.app_trace_dir, &paths.app_profile_dir, "app"),
                    ];
                    for (src, dst, label) in profile_dirs {
                        if let Err(e) = lock.scheduler.process(&lock.config, src, dst) {
                            log::error!(
                                "Failed to process user {} {} profiles: {:?}",
                                user_id,
                                label,
                                e
                            );
                        }
                    }
                }
                Ok(None) => {}
                Err(e) => log::error!("Failed to process user {} profiles: {:?}", user_id, e),
            }
        }
        Ok(())
    }
    fn report(&self, usage_setting: i32, user_ids: &[i32]) -> BinderResult<String> {
        log::info!(
            "Binder report() called with usage_setting {usage_setting} for users {user_ids:?}"
        );

        if !is_debuggable() && usage_setting != 1 {
            return Err(Status::new_service_specific_error(
                1,
                Some(c"Usage and diagnostics consent not granted"),
            ));
        }

        self.process(user_ids)?;

        let lock = &mut *self.lock();
        let mut ce_reports = Vec::new();

        for &user_id in user_ids {
            if let Some(ce_paths) =
                get_user_paths(user_id, "report").map_err(err_to_binder_status)?
            {
                let ce_report = pack_report(&ce_paths, user_id as u32, &lock.config, usage_setting);

                let ce_report_name = match ce_report {
                    Ok(name) => name,
                    Err(e) => {
                        log::error!("Failed to pack CE report for user {}: {:?}", user_id, e);
                        continue;
                    }
                };

                let ce_report_file = ce_paths.report_dir.join(format!("{}.zip", ce_report_name));

                ce_reports.push(ce_report_file);
            }
        }

        if ce_reports.is_empty() {
            return Err(Status::new_service_specific_error(
                1,
                Some(c"No report generated for any user"),
            ));
        }

        // Clear trace log
        lock.scheduler.clear_trace_log().map_err(err_to_binder_status)?;

        if !is_debuggable() {
            let filename = ce_reports[0]
                .file_stem()
                .ok_or_else(|| {
                    Status::new_service_specific_error(1, Some(c"Malformed report path"))
                })?
                .to_string_lossy()
                .into_owned();
            return Ok(filename);
        }

        // Special handling for debuggable builds (userdebug/eng) to merge per-user reports
        // into a single report in legacy DE storage for uploaders to consume.
        let legacy_paths = ProfcollectPaths::legacy();
        cleanup_old_user_data(&legacy_paths);

        let filename = pack_merged_report(&ce_reports, &legacy_paths.report_dir, &lock.config)
            .context("Failed to pack legacy report.")
            .map_err(err_to_binder_status)?;

        // Delete CE reports after merging
        for path in ce_reports {
            if let Err(e) = remove_file(&path) {
                log::warn!("Failed to delete CE report file {}: {:?}", path.display(), e);
            }
        }
        Ok(filename)
    }
    fn get_supported_provider(&self) -> BinderResult<String> {
        Ok(self.lock().scheduler.get_trace_provider_name().to_string())
    }

    fn registerProviderStatusCallback(
        &self,
        cb: &binder::Strong<dyn IProviderStatusCallback>,
    ) -> BinderResult<()> {
        if self.lock().scheduler.is_provider_ready() {
            if let Err(e) = cb.onProviderReady() {
                log::error!("Failed to call ProviderStatusCallback {e:?}");
            }
            return Ok(());
        }
        if !is_debuggable() {
            // On user builds, ETM trace provider using TRBE is ready immediately at boot.
            // On debuggable builds, we may need to wait for ETM trace provider using ETR.
            return Err(Status::new_service_specific_error(
                1,
                Some(c"Trace provider cannot become ready on user build"),
            ));
        }

        let cb_binder: SpIBinder = cb.as_binder();
        self.lock().scheduler.register_provider_ready_callback(Box::new(move || {
            if let Ok(cb) = cb_binder.into_interface::<dyn IProviderStatusCallback>() {
                if let Err(e) = cb.onProviderReady() {
                    log::error!("Failed to call ProviderStatusCallback {e:?}")
                }
            } else {
                log::error!("SpIBinder is not a IProviderStatusCallback.");
            }
        }));
        Ok(())
    }
}

impl ProfcollectdBinderService {
    pub fn new() -> Result<Self> {
        let new_scheduler = Scheduler::new()?;
        let new_config = Config::from_env()?;

        let legacy_paths = ProfcollectPaths::legacy();
        let config_changed = read_to_string(&legacy_paths.config_file)
            .ok()
            .and_then(|s| Config::from_str(&s).ok())
            .filter(|c| new_config == *c)
            .is_none();

        if config_changed {
            log::info!("Config change detected, resetting profcollect.");

            write(&legacy_paths.config_file, new_config.to_string())?;
            new_scheduler.clear_trace_log()?;
        }

        Ok(ProfcollectdBinderService {
            lock: Mutex::new(Lock { scheduler: new_scheduler, config: new_config }),
        })
    }

    fn lock(&self) -> MutexGuard<'_, Lock> {
        self.lock.lock().unwrap()
    }
}

fn get_user_paths(user_id: i32, action_name: &str) -> Result<Option<ProfcollectPaths>> {
    if user_id < 0 {
        return Err(anyhow!("Invalid user ID"));
    }
    let paths = ProfcollectPaths::ce(user_id as u32);
    if !paths.check_available() {
        log::info!("Storage for user {} locked or unavailable. Skipping {}.", user_id, action_name);
        return Ok(None);
    }
    paths.ensure_subdirs()?;
    Ok(Some(paths))
}
