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

#include "file_io_utils.h"

#include <fcntl.h>

#include <filesystem>

#include <android-base/file.h>
#include <android-base/logging.h>

namespace simpleperf {

LineReader::LineReader(std::string_view file_path)
    : ifs_(std::filesystem::path(file_path)), buf_() {}

android::base::unique_fd FileHelper::OpenReadOnly(const std::string& filename) {
  int fd = TEMP_FAILURE_RETRY(open(filename.c_str(), O_RDONLY | O_BINARY));
  return android::base::unique_fd(fd);
}

android::base::unique_fd FileHelper::OpenWriteOnly(const std::string& filename) {
  int fd = TEMP_FAILURE_RETRY(open(filename.c_str(), O_WRONLY | O_BINARY | O_CREAT, 0644));
  return android::base::unique_fd(fd);
}

std::vector<std::string> GetEntriesInDir(std::string_view dirpath) {
  std::vector<std::string> result;
  std::error_code ec{};

  auto it = std::filesystem::directory_iterator(dirpath, ec);
  while (it != std::filesystem::directory_iterator()) {
    if (ec) {
      break;
    }
    result.emplace_back(it->path().filename().string());
    it.increment(ec);
  }

  if (ec) {
    LOG(DEBUG) << dirpath << " can't be opened " << ec.message();
  }

  return result;
}

std::vector<std::string> GetSubDirs(std::string_view dirpath) {
  std::vector<std::string> result;
  std::error_code ec{};

  auto it = std::filesystem::directory_iterator(dirpath, ec);
  while (it != std::filesystem::directory_iterator()) {
    if (ec) {
      break;
    }
    if (it->is_directory(ec)) {
      result.emplace_back(it->path().filename().string());
    }
    if (ec) {
      LOG(DEBUG) << dirpath << " can't be opened " << ec.message();
      break;
    }

    it.increment(ec);
  }

  if (ec) {
    LOG(DEBUG) << dirpath << " can't be opened " << ec.message();
  }

  return result;
}

bool IsDir(std::string_view dirpath) {
  std::error_code ec;
  auto result = std::filesystem::is_directory(dirpath, ec);
  return (ec) ? false : result;
}

bool IsRegularFile(std::string_view filename) {
  std::error_code ec;
  auto result = std::filesystem::is_regular_file(filename, ec);
  return (ec) ? false : result;
}

uint64_t GetFileSize(std::string_view filename) {
  std::error_code ec;
  auto result = std::filesystem::file_size(filename, ec);
  return (ec) ? 0 : result;
}

}  // namespace simpleperf
