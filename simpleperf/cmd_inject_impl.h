/*
 * Copyright (C) 2026 The Android Open Source Project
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

#include <memory>
#include <set>
#include <vector>

#include "RegEx.h"
#include "thread_tree.h"

namespace simpleperf {

class ProcessFilter {
 public:
  explicit ProcessFilter(const ThreadTree& thread_tree) : thread_tree_(thread_tree) {}

  void ExcludeProcess(const std::set<pid_t>& pids) {
    excluded_pids_.insert(pids.begin(), pids.end());
  }

  void ExcludeProcessNames(const std::vector<std::unique_ptr<RegEx>>& exclude_process_names) {
    exclude_process_names_ = &exclude_process_names;
  }

  bool ShouldExcludePid(pid_t pid) const {
    if (excluded_pids_.count(pid) > 0) {
      return true;
    }
    if (exclude_process_names_ != nullptr && !exclude_process_names_->empty()) {
      const ThreadEntry* process = thread_tree_.FindThread(pid);
      if (process != nullptr) {
        for (const auto& regex : *exclude_process_names_) {
          if (regex->Search(process->comm)) {
            return true;
          }
        }
      }
    }
    return false;
  }

 private:
  const ThreadTree& thread_tree_;
  std::set<pid_t> excluded_pids_;
  const std::vector<std::unique_ptr<RegEx>>* exclude_process_names_ = nullptr;
};

}  // namespace simpleperf
