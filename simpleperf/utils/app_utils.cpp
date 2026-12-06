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

#include "app_utils.h"

#include <android-base/logging.h>
#include <packagelistparser/packagelistparser.h>
#include <unistd.h>
#include <cstring>
#if defined(__ANDROID__)
#include "com_android_apex.h"
#endif

namespace simpleperf {

std::optional<AppInfo> GetAppInfo(const std::string& package_name,
                                  const std::string& packages_list_path) {
  auto map = GetAppInfoMap(packages_list_path);
  auto it = map.find(package_name);
  if (it != map.end()) {
    return it->second;
  }
  return std::nullopt;
}

std::unordered_map<std::string, AppInfo> GetAppInfoMap(const std::string& packages_list_path) {
  std::unordered_map<std::string, AppInfo> result;
  auto callback = [](pkg_info* info, void* userdata) -> bool {
    auto* map = static_cast<std::unordered_map<std::string, AppInfo>*>(userdata);
    bool profileable =
        (info->profileable == PKG_PROFILEABLE || info->profileable == PKG_PROFILEABLE_FROM_SHELL);
    uint64_t version_code = info->version_code > 0 ? static_cast<uint64_t>(info->version_code) : 0;
    map->emplace(info->name, AppInfo{
                                 .app_id = info->uid,
                                 .profileable = profileable,
                                 .version_code = version_code,
                             });
    packagelist_free(info);
    return true;
  };

  if (!packagelist_parse_file(packages_list_path.c_str(), callback, &result)) {
    LOG(ERROR) << "packagelist_parse_file failed for " << packages_list_path;
  }
  return result;
}

#if defined(__ANDROID__)
std::unordered_map<std::string, uint64_t> GetActiveApexModuleMap(
    const std::string& apex_info_list_path) {
  std::unordered_map<std::string, uint64_t> result;
  auto info_list = com::android::apex::readApexInfoList(apex_info_list_path.c_str());
  if (info_list.has_value()) {
    for (const auto& info : info_list->getApexInfo()) {
      if (info.getIsActive()) {
        result[info.getModuleName()] = info.getVersionCode();
      }
    }
  }
  return result;
}
#endif

}  // namespace simpleperf
