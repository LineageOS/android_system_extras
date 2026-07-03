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

#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <optional>
#include <print>
#include <set>
#include <string>
#include <vector>

#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>

namespace simpleperf {

constexpr size_t SafeStrlen(const char* s, const char* end) {
  const char* p = s;
  while (p < end && *p != '\0') {
    p++;
  }
  return p - s;
}

template <typename... Args>
void PrintIndented(size_t indent, std::format_string<Args...> fmt, Args&&... args) {
  std::print("{:>{}}", "", indent * 2);
  std::print(fmt, std::forward<Args>(args)...);
}

template <typename... Args>
void FprintIndented(std::FILE* fp, size_t indent, std::format_string<Args...> fmt, Args&&... args) {
  std::print(fp, "{:>{}}", "", indent * 2);
  std::print(fp, fmt, std::forward<Args>(args)...);
}

template <typename T>
std::optional<std::set<T>> ParseUintVector(const std::string& s) {
  std::set<T> result;
  T value;
  for (const auto& p : android::base::Split(s, ",")) {
    if (!android::base::ParseUint(p.c_str(), &value, std::numeric_limits<T>::max())) {
      LOG(ERROR) << "Invalid Uint '" << p << "' in " << s;
      return std::nullopt;
    }
    result.insert(value);
  }
  return result;
}

std::string ReadableCount(uint64_t count);
std::string ReadableBytes(uint64_t bytes);

std::string BitsToString(const std::vector<bool>& bits);

}  // namespace simpleperf
