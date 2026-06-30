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

#include <cstdint>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <android-base/unique_fd.h>

namespace simpleperf {

#ifdef _WIN32
constexpr auto CLOSE_ON_EXEC_MODE = "";
constexpr auto OS_PATH_SEPARATOR = '\\';
#else
constexpr auto CLOSE_ON_EXEC_MODE = "e";
constexpr auto OS_PATH_SEPARATOR = '/';
#endif

class LineReader {
 public:
  explicit LineReader(std::string_view file_path);
  bool Ok() const { return ifs_.good(); }
  std::string* ReadLine() { return (std::getline(ifs_, buf_)) ? &buf_ : nullptr; }

 private:
  std::ifstream ifs_;
  std::string buf_;
};

namespace FileHelper {
android::base::unique_fd OpenReadOnly(const std::string& filename);
android::base::unique_fd OpenWriteOnly(const std::string& filename);
}  // namespace FileHelper

std::vector<std::string> GetEntriesInDir(std::string_view dirpath);
std::vector<std::string> GetSubDirs(std::string_view dirpath);

bool IsDir(std::string_view dirpath);
bool IsRegularFile(std::string_view filename);
uint64_t GetFileSize(std::string_view filename);

}  // namespace simpleperf
