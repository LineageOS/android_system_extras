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

#include "string_utils.h"

#include <algorithm>

#include "math_utils.h"

namespace simpleperf {

size_t SafeStrlen(const char* s, const char* end) {
  const char* p = s;
  while (p < end && *p != '\0') {
    p++;
  }
  return p - s;
}

std::string ReadableCount(uint64_t count) {
  std::string s = std::to_string(count);
  for (size_t i = s.size() - 1, j = 1; i > 0; --i, ++j) {
    if (j == 3) {
      s.insert(s.begin() + i, ',');
      j = 0;
    }
  }
  return s;
}

std::string ReadableBytes(uint64_t bytes) {
  if (bytes >= kMegabyte) {
    return std::format("{:.2f} MB", static_cast<double>(bytes) / kMegabyte);
  }
  if (bytes >= kKilobyte) {
    return std::format("{:.2f} KB", static_cast<double>(bytes) / kKilobyte);
  }
  return std::format("{} B", bytes);
}

std::string BitsToString(const std::vector<bool>& bits) {
  std::string s = "0b";
  s.reserve(bits.size() + 2);
  for (auto it = bits.rbegin(); it != bits.rend(); ++it) {
    s.push_back(*it ? '1' : '0');
  }
  return s;
}

}  // namespace simpleperf
