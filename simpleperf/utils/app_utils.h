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
#include <string>
#include <unordered_map>

namespace simpleperf {

struct AppInfo {
  uint32_t app_id;
  bool profileable;
};

// Returns true if the app is found, and populates info.
bool GetAppInfo(const std::string& package_name, AppInfo* info,
                const std::string& packages_list_path = "/data/system/packages.list");

#if defined(__ANDROID__)
// Reads active APEX module version codes from apex-info-list.xml (default:
// /apex/apex-info-list.xml).
std::unordered_map<std::string, uint64_t> GetActiveApexModuleMap(
    const std::string& apex_info_list_path = "/apex/apex-info-list.xml");
#endif

}  // namespace simpleperf
