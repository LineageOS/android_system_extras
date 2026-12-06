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
#include <string_view>
#include <vector>

namespace simpleperf {

class OneTimeFreeAllocator {
 public:
  explicit OneTimeFreeAllocator(size_t unit_size = 8192u);
  OneTimeFreeAllocator(OneTimeFreeAllocator&& other) noexcept;
  OneTimeFreeAllocator& operator=(OneTimeFreeAllocator&& other) noexcept;
  ~OneTimeFreeAllocator();

  void Clear();
  const char* AllocateString(std::string_view s);

 private:
  size_t unit_size_;
  std::vector<char*> v_;
  char* cur_;
  char* end_;
};

}  // namespace simpleperf
