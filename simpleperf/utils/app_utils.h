/*
 * Copyright (C) 2026 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>

#if defined(__ANDROID__)
#include <cutils/android_filesystem_config.h>
#include <unistd.h>
#endif

namespace simpleperf {

#if defined(__ANDROID__)
constexpr bool IsAppUid(uint32_t uid) {
  return (uid % AID_USER_OFFSET) >= AID_APP_START;
}

inline std::optional<uint32_t> GetAppIdFromUid(uint32_t uid) {
  return IsAppUid(uid) ? std::optional<uint32_t>(uid % AID_USER_OFFSET) : std::nullopt;
}

inline bool IsInAppUid() {
  return IsAppUid(getuid());
}
#endif

struct AppInfo {
  uint32_t app_id = 0;
  bool profileable = false;
  uint64_t version_code = 0;
};

// Returns AppInfo if the app is found in packages_list_path.
std::optional<AppInfo> GetAppInfo(
    const std::string& package_name,
    const std::string& packages_list_path = "/data/system/packages.list");

std::unordered_map<std::string, AppInfo> GetAppInfoMap(
    const std::string& packages_list_path = "/data/system/packages.list");

#if defined(__ANDROID__)
// Reads active APEX module version codes from apex-info-list.xml (default:
// /apex/apex-info-list.xml).
std::unordered_map<std::string, uint64_t> GetActiveApexModuleMap(
    const std::string& apex_info_list_path = "/apex/apex-info-list.xml");
#endif

}  // namespace simpleperf
