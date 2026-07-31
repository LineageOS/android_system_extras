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

#pragma once

#include <sys/types.h>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace simpleperf {

std::optional<std::set<int>> GetCpusFromString(const std::string& s);
std::string ToCpuString(const std::set<int>& cpus);
std::string ToPidString(const std::set<pid_t>& pids);
std::optional<uint32_t> GetUidForProcess(pid_t pid);
std::optional<std::set<pid_t>> GetTidsFromString(const std::string& s, bool check_if_exists);
std::optional<std::set<pid_t>> GetPidsFromStrings(const std::vector<std::string>& strs,
                                                  bool check_if_exists,
                                                  bool support_progress_name_regex);

}  // namespace simpleperf
