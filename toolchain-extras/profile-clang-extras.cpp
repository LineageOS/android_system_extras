/*
 * Copyright (C) 2020 The Android Open Source Project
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

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>

#include <android/log.h>
#include "profile-extras.h"

extern "C" {

static sighandler_t chained_signal_handler = SIG_ERR;

// Declared weak to avoid a circular dependency between libprofile-clang-extras and
// libasync_safe when building with coverage enabled (where libasync_safe depends
// on this module).
[[gnu::weak]] int async_safe_format_log(int priority, const char* tag, const char* fmt, ...)
    __printflike(3, 4);

#ifndef __CONTINUOUS_COVERAGE_MODE__
int __llvm_profile_write_file(void);
#endif  // __CONTINUOUS_COVERAGE_MODE__

static void llvm_signal_handler([[maybe_unused]] int signum) {
  // In case of racing signals, just have _some_ unique ID to print so logs can be untangled.
  // Address of a stack variable should work.
  uintptr_t id = reinterpret_cast<uintptr_t>(&signum);
  if (async_safe_format_log) {
    async_safe_format_log(ANDROID_LOG_INFO, "llvm_coverage",
                          "Beginning write of llvm coverage (#%" PRIuPTR ")...", id);
  }

  // TODO(pirama) Only disable __llvm_profile_write_file call to begin with.
  // After continuous mode is stable, stop registering the signal handler.
#ifndef __CONTINUOUS_COVERAGE_MODE__
  __llvm_profile_write_file();
  if (async_safe_format_log) {
    async_safe_format_log(ANDROID_LOG_INFO, "llvm_coverage",
                          "Write of llvm coverage (#%" PRIuPTR ") finished!", id);
  }
#endif  // __CONTINUOUS_COVERAGE_MODE__

  if (chained_signal_handler != SIG_ERR && chained_signal_handler != SIG_IGN &&
      chained_signal_handler != SIG_DFL) {
    (chained_signal_handler)(signum);
  }

  if (async_safe_format_log) {
    async_safe_format_log(ANDROID_LOG_INFO, "llvm_coverage",
                          "Exiting llvm coverage handler (#%" PRIuPTR ")", id);
  }
}

// Initialize libprofile-extras:
//
// - Install a signal handler that triggers __llvm_profile_write_file on
// <COVERAGE_FLUSH_SIGNAL>.
//
// We want this initializer to run during load time.  In addition to marking
// this function as a constructor, we link this library with `--whole-archive`
// to force this function to be included in the output.
[[gnu::constructor]] static int init_profile_extras(void) {
  if (chained_signal_handler != SIG_ERR) {
    return -1;
  }
  sighandler_t ret1 = signal(COVERAGE_FLUSH_SIGNAL, llvm_signal_handler);
  if (ret1 == SIG_ERR) {
    return -1;
  }
  chained_signal_handler = ret1;

  return 0;
}
}
