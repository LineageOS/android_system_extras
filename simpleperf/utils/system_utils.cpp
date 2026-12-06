/*
 * Copyright (C) 2015 The Android Open Source Project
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

#include "system_utils.h"

#if defined(__linux__)
#include <string.h>
#include <sys/capability.h>
#endif

#if defined(__ANDROID__)
#include <private/android_filesystem_config.h>
#endif
#include <unistd.h>

#include <array>
#include <string>

#include <android-base/strings.h>
#include <build/version.h>

#include "environment.h"

namespace simpleperf {

namespace {
struct LogMapping {
  std::string_view name;
  android::base::LogSeverity severity;
};

constexpr std::array<LogMapping, 6> log_severity_map = {{
    {"verbose", android::base::VERBOSE},
    {"debug", android::base::DEBUG},
    {"info", android::base::INFO},
    {"warning", android::base::WARNING},
    {"error", android::base::ERROR},
    {"fatal", android::base::FATAL},
}};

}  // namespace

bool GetLogSeverity(std::string_view name, android::base::LogSeverity* severity) {
  for (const auto& [key, val] : log_severity_map) {
    if (key == name) {
      if (severity != nullptr) {
        *severity = val;
      }
      return true;
    }
  }
  return false;
}

std::string_view GetLogSeverityName() {
  android::base::LogSeverity severity = android::base::GetMinimumLogSeverity();
  for (const auto& [key, val] : log_severity_map) {
    if (severity == val) {
      return key;
    }
  }
  return "info";
}

bool IsRoot() {
  static int is_root = -1;
  if (is_root == -1) {
#if defined(__linux__)
    is_root = (getuid() == 0) ? 1 : 0;
#else
    is_root = 0;
#endif
  }
  return is_root == 1;
}

bool IsProfcollectd() {
#if defined(__ANDROID__)
  return getuid() == AID_PROFCOLLECTD;
#else
  return false;
#endif
}

bool HasSystemWideRecordingAbility() {
  static int has_ability = -1;
  if (has_ability == -1) {
    has_ability = 0;
#if defined(__linux__)
    std::optional<int> paranoid = ReadPerfEventAllowStatus();
    // It follows the check of perf_allow_cpu() in the Linux kernel, which allows CPU events
    // without capabilities if perf_event_paranoid <= 0:
    // https://github.com/torvalds/linux/blob/0e35b9b6ec0ffcc5e23cbdec09f5c622ad532b53/include/linux/perf_event.h#L1795
    if (paranoid.has_value() && paranoid.value() <= 0) {
      has_ability = 1;
    } else {
      __user_cap_header_struct header;
      memset(&header, 0, sizeof(header));
      header.version = _LINUX_CAPABILITY_VERSION_3;
      header.pid = 0;

      __user_cap_data_struct data[2];
      memset(data, 0, sizeof(data));

      if (capget(&header, data) == 0) {
        uint64_t effective = (static_cast<uint64_t>(data[1].effective) << 32) | data[0].effective;
        uint64_t cap_perfmon_mask = 1ULL << 38;
        uint64_t cap_sys_admin_mask = 1ULL << 21;
        if ((effective & cap_perfmon_mask) != 0 || (effective & cap_sys_admin_mask) != 0) {
          has_ability = 1;
        }
      }
    }
#endif
  }
  return has_ability == 1;
}

size_t GetPageSize() {
#if defined(__linux__)
  return sysconf(_SC_PAGE_SIZE);
#else
  return 4096;
#endif
}

constexpr int SIMPLEPERF_VERSION = 1;

std::string GetSimpleperfVersion() {
  return android::base::StrCat(std::to_string(SIMPLEPERF_VERSION), ".build.",
                               android::build::GetBuildNumber());
}

}  // namespace simpleperf
