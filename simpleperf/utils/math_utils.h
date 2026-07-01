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

#include <android-base/logging.h>
#include <cstdint>
#include <expected>
#include <limits>
#include <string_view>

namespace simpleperf {

static constexpr size_t kKilobyte = 1024;
static constexpr size_t kMegabyte = 1024 * kKilobyte;
static constexpr uint64_t kGigabyte = 1024 * kMegabyte;

static inline uint64_t AlignDown(uint64_t value, uint64_t alignment) {
  return value & ~(alignment - 1);
}

static inline uint64_t Align(uint64_t value, uint64_t alignment) {
  return AlignDown(value + alignment - 1, alignment);
}

constexpr bool IsPowerOfTwo(uint64_t value) {
  return (value != 0 && ((value & (value - 1)) == 0));
}

constexpr std::expected<uint64_t, std::string_view> SafeAdd(uint64_t a, uint64_t b) {
  uint64_t result = 0;
  if (__builtin_add_overflow(a, b, &result)) {
    return std::unexpected("overflow");
  }
  return result;
}

constexpr void OverflowSafeAdd(uint64_t& dest, uint64_t add) {
  if (auto result = SafeAdd(dest, add)) {
    dest = *result;
  } else {
    LOG(WARNING) << "Branch count overflow happened.";
    dest = std::numeric_limits<uint64_t>::max();
  }
}

template <typename T>
static inline void HashCombine(size_t& seed, const T& val) {
  seed ^= std::hash<T>()(val) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
}

}  // namespace simpleperf
