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

#include "memory_utils.h"

#include <algorithm>
#include <cstring>

namespace simpleperf {

OneTimeFreeAllocator::OneTimeFreeAllocator(size_t unit_size)
    : unit_size_(unit_size), cur_(nullptr), end_(nullptr) {}

OneTimeFreeAllocator::OneTimeFreeAllocator(OneTimeFreeAllocator&& other) noexcept
    : unit_size_(other.unit_size_), v_(std::move(other.v_)), cur_(other.cur_), end_(other.end_) {
  other.cur_ = nullptr;
  other.end_ = nullptr;
}

OneTimeFreeAllocator& OneTimeFreeAllocator::operator=(OneTimeFreeAllocator&& other) noexcept {
  if (this != &other) {
    Clear();
    unit_size_ = other.unit_size_;
    v_ = std::move(other.v_);
    cur_ = other.cur_;
    end_ = other.end_;
    other.cur_ = nullptr;
    other.end_ = nullptr;
  }
  return *this;
}

OneTimeFreeAllocator::~OneTimeFreeAllocator() {
  Clear();
}

void OneTimeFreeAllocator::Clear() {
  for (auto& p : v_) {
    delete[] p;
  }
  v_.clear();
  cur_ = nullptr;
  end_ = nullptr;
}

const char* OneTimeFreeAllocator::AllocateString(std::string_view s) {
  size_t size = s.size() + 1;
  if (size > static_cast<size_t>(end_ - cur_)) {
    size_t alloc_size = std::max(size, unit_size_);
    char* p = new char[alloc_size];
    v_.push_back(p);
    cur_ = p;
    end_ = p + alloc_size;
  }
  memcpy(cur_, s.data(), s.size());
  cur_[s.size()] = '\0';
  const char* result = cur_;
  cur_ += size;
  return result;
}

}  // namespace simpleperf
