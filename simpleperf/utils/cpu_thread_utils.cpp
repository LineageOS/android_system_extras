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

#include "cpu_thread_utils.h"

#include <string>

#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#if defined(__linux__)
#include <procinfo/process.h>
#endif

#include "RegEx.h"
#include "environment.h"
#include "file_io_utils.h"

namespace simpleperf {

using android::base::ParseInt;
using android::base::Split;
using android::base::StrCat;

// Parse a line like: 0,1-3, 5, 7-8
std::optional<std::set<int>> GetCpusFromString(const std::string& s) {
  std::string str;
  for (char c : s) {
    if (!isspace(c)) {
      str += c;
    }
  }
  std::set<int> cpus;
  int cpu1;
  int cpu2;
  for (const std::string& p : Split(str, ",")) {
    size_t split_pos = p.find('-');
    if (split_pos == std::string::npos) {
      if (!ParseInt(p, &cpu1, 0)) {
        LOG(ERROR) << "failed to parse cpu: " << p;
        return std::nullopt;
      }
      cpus.insert(cpu1);
    } else {
      if (!ParseInt(p.substr(0, split_pos), &cpu1, 0) ||
          !ParseInt(p.substr(split_pos + 1), &cpu2, 0) || cpu1 > cpu2) {
        LOG(ERROR) << "failed to parse cpu: " << p;
        return std::nullopt;
      }
      while (cpu1 <= cpu2) {
        cpus.insert(cpu1++);
      }
    }
  }
  return cpus;
}

std::string ToCpuString(const std::set<int>& cpus) {
  if (cpus.empty()) {
    return "";
  }
  auto it = cpus.begin();
  int cpu1 = -1;
  int cpu2 = -1;
  std::string s;
  auto add_cpu_range = [&]() {
    if (!s.empty()) {
      s.push_back(',');
    }
    if (cpu1 == cpu2) {
      s += std::to_string(cpu1);
    } else {
      s += std::to_string(cpu1) + "-" + std::to_string(cpu2);
    }
  };

  for (int cpu : cpus) {
    if (cpu1 == -1) {
      cpu1 = cpu2 = cpu;
    } else if (cpu2 + 1 == cpu) {
      cpu2 = cpu;
    } else {
      add_cpu_range();
      cpu1 = cpu2 = cpu;
    }
  }
  add_cpu_range();
  return s;
}

std::string ToPidString(const std::set<pid_t>& pids) {
  std::string s;
  for (pid_t pid : pids) {
    if (!s.empty()) {
      s.push_back(',');
    }
    s += std::to_string(pid);
  }
  return s;
}

std::optional<uint32_t> GetUidForProcess([[maybe_unused]] pid_t pid) {
#if defined(__linux__)
  android::procinfo::ProcessInfo process_info;
  if (android::procinfo::GetProcessInfo(pid, &process_info)) {
    return process_info.uid;
  }
#endif
  return std::nullopt;
}

std::optional<std::set<pid_t>> GetTidsFromString(const std::string& s, bool check_if_exists) {
  std::set<pid_t> tids;
  for (const auto& p : Split(s, ",")) {
    int tid;
    if (!ParseInt(p.c_str(), &tid, 0)) {
      LOG(ERROR) << "Invalid tid '" << p << "'";
      return std::nullopt;
    }
    if (check_if_exists && !IsDir(StrCat("/proc/", std::to_string(tid)))) {
      LOG(ERROR) << "Non existing thread '" << tid << "'";
      return std::nullopt;
    }
    tids.insert(tid);
  }
  return tids;
}

std::optional<std::set<pid_t>> GetPidsFromStrings(const std::vector<std::string>& strs,
                                                  bool check_if_exists,
                                                  bool support_progress_name_regex) {
  std::set<pid_t> pids;
  std::vector<std::unique_ptr<RegEx>> regs;
  for (const auto& s : strs) {
    for (const auto& p : Split(s, ",")) {
      int pid;
      if (ParseInt(p.c_str(), &pid, 0)) {
        if (check_if_exists && !IsDir(StrCat("/proc/", std::to_string(pid)))) {
          LOG(ERROR) << "no process with pid " << pid;
          return std::nullopt;
        }
        pids.insert(pid);
      } else if (support_progress_name_regex) {
        auto reg = RegEx::Create(p);
        if (!reg) {
          return std::nullopt;
        }
        regs.emplace_back(std::move(reg));
      } else {
        LOG(ERROR) << "invalid pid: " << p;
        return std::nullopt;
      }
    }
  }
  if (!regs.empty()) {
#if defined(__linux__)
    for (pid_t pid : GetAllProcesses()) {
      std::string process_name = GetCompleteProcessName(pid);
      if (process_name.empty()) {
        continue;
      }
      for (const auto& reg : regs) {
        if (reg->ThreadUnsafeSearch(process_name)) {
          pids.insert(pid);
          break;
        }
      }
    }
#else   // defined(__linux__)
    LOG(ERROR) << "progress name regex isn't supported";
    return std::nullopt;
#endif  // defined(__linux__)
  }
  return pids;
}

}  // namespace simpleperf
