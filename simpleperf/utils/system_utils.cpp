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

#include <unistd.h>

#include <array>
#include <format>

#include <build/version.h>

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

size_t GetPageSize() {
#if defined(__linux__)
  return sysconf(_SC_PAGE_SIZE);
#else
  return 4096;
#endif
}

constexpr int SIMPLEPERF_VERSION = 1;

std::string GetSimpleperfVersion() {
  return std::format("{}.build.{}", SIMPLEPERF_VERSION, android::build::GetBuildNumber());
}

}  // namespace simpleperf
