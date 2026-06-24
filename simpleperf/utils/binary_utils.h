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
#include <cstring>
#include <string>
#include <type_traits>

#include <android-base/macros.h>

namespace simpleperf {

template <class T>
void MoveFromBinaryFormat(T& data, const char*& p) {
  static_assert(std::is_standard_layout<T>::value, "not standard layout");
  memcpy(&data, p, sizeof(T));
  p += sizeof(T);
}

template <class T>
void MoveFromBinaryFormat(T& data, char*& p) {
  static_assert(std::is_standard_layout<T>::value, "not standard layout");
  memcpy(&data, p, sizeof(T));
  p += sizeof(T);
}

template <class T>
void MoveFromBinaryFormat(T* data_p, size_t n, const char*& p) {
  static_assert(std::is_standard_layout<T>::value, "not standard layout");
  size_t size = n * sizeof(T);
  memcpy(data_p, p, size);
  p += size;
}

template <class T>
void MoveToBinaryFormat(const T& data, char*& p) {
  static_assert(std::is_standard_layout<T>::value, "not standard layout");
  memcpy(p, &data, sizeof(T));
  p += sizeof(T);
}

template <class T>
void MoveToBinaryFormat(const T* data_p, size_t n, char*& p) {
  static_assert(std::is_standard_layout<T>::value, "not standard layout");
  size_t size = n * sizeof(T);
  memcpy(p, data_p, size);
  p += size;
}

struct BinaryReader {
 public:
  BinaryReader(const char* head, size_t size) : head(head), end(head + size), error(false) {}

  size_t LeftSize() const { return end - head; }

  bool CheckLeftSize(size_t size) {
    if (UNLIKELY(error)) {
      return false;
    }
    if (UNLIKELY(LeftSize() < size)) {
      error = true;
      return false;
    }
    return true;
  }

  void Move(size_t size) {
    if (CheckLeftSize(size)) {
      head += size;
    }
  }

  template <class T>
  void Read(T& data) {
    static_assert(std::is_standard_layout<T>::value, "not standard layout");
    if (UNLIKELY(error)) {
      return;
    }
    if (UNLIKELY(LeftSize() < sizeof(T))) {
      error = true;
    } else {
      memcpy(&data, head, sizeof(T));
      head += sizeof(T);
    }
  }

  template <class T>
  void Read(T* data_p, size_t n) {
    static_assert(std::is_standard_layout<T>::value, "not standard layout");
    if (UNLIKELY(error)) {
      return;
    }
    size_t size;
    if (UNLIKELY(__builtin_mul_overflow(n, sizeof(T), &size) || LeftSize() < size)) {
      error = true;
    } else {
      memcpy(data_p, head, size);
      head += size;
    }
  }

  std::string ReadString() {
    if (UNLIKELY(error)) {
      return "";
    }
    std::string result;
    while (head < end && *head != '\0') {
      result.push_back(*head++);
    }
    if (LIKELY(head < end && *head == '\0')) {
      head++;
      return result;
    }
    error = true;
    return "";
  }

  const char* head;
  const char* end;
  bool error;
};

uint64_t ConvertBytesToValue(const char* bytes, uint32_t size);

bool XzDecompress(const std::string& compressed_data, std::string* decompressed_data);

}  // namespace simpleperf
