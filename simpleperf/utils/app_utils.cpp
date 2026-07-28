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

struct PackageListCallbackArg {
  const char* name;
  pkg_info* info;
};

bool GetAppInfo(const std::string& package_name, AppInfo* info,
                const std::string& packages_list_path) {
  PackageListCallbackArg arg;
  arg.name = package_name.c_str();
  arg.info = nullptr;

  auto callback = [](pkg_info* info, void* userdata) -> bool {
    PackageListCallbackArg* arg = static_cast<PackageListCallbackArg*>(userdata);
    if (strcmp(arg->name, info->name) == 0) {
      arg->info = info;
      return false;  // Stop parsing
    }
    packagelist_free(info);
    return true;
  };

  bool parse_ok = packagelist_parse_file(packages_list_path.c_str(), callback, &arg);

  if (!parse_ok) {
    LOG(ERROR) << "packagelist_parse_file failed for " << packages_list_path;
    return false;
  }

  if (arg.info == nullptr) {
    LOG(DEBUG) << "package " << package_name << " not found in " << packages_list_path;
    return false;
  }

  info->app_id = arg.info->uid;
  info->profileable = (arg.info->profileable == PKG_PROFILEABLE ||
                       arg.info->profileable == PKG_PROFILEABLE_FROM_SHELL);

  packagelist_free(arg.info);
  return true;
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
