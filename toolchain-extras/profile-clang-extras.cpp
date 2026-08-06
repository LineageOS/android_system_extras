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
int __llvm_profile_write_file(void);
}

namespace android::code_coverage {
// Describes a module to dump code coverage information for.
// Never mutated once published to `module_list_head`.
struct CodeCoverageModule {
  // Pointer to a function that will dump counters to an appropriate file.
  // Never nullptr.
  int (*write_profile_function)(void) = nullptr;
  // Pointer to a CodeCoverageModule with `static` storage duration (or
  // nullptr).
  const CodeCoverageModule* next = nullptr;
};

// Contains all currently-registered modules. Elements are immutable. Does not
// support deregistration. Global must be shared with an identical set of DSOs
// as `signal_handler_installed`. Usage is atomic since `dlopen` may run
// concurrently with coverage dumping.
__attribute__((visibility("default"))) const CodeCoverageModule* module_list_head = nullptr;

// Set to true by init_profile_extras after we've installed our signal handler.
__attribute__((visibility("default"))) bool signal_handler_installed = false;

constexpr static bool kIsContinuousCoverage =
#ifdef __CONTINUOUS_COVERAGE_MODE__
    true;
#else
    false;
#endif

// Returns the number of modules dumped.
size_t dump_all_coverage_data() {
  const CodeCoverageModule* head = __atomic_load_n(&module_list_head, __ATOMIC_ACQUIRE);

  size_t num_processed = 0;
  // N.B., no atomics needed here since the list from `head` is immutable, and we acquired above.
  while (head) {
    ++num_processed;
    head->write_profile_function();
    head = head->next;
  }
  return num_processed;
}

static void install_self_in_module_list() {
  static CodeCoverageModule my_module = {};

  // NOTE: It's unclear if it's reasonably possible to call this function
  // more than once. That said, if we do so unchecked, we're introducing data
  // races and a potential infloop (since a `next` field may point to
  // `my_module` already, leading to a cycle), so just do the cheap check.
  if (my_module.write_profile_function) {
    return;
  }

  my_module.write_profile_function = __llvm_profile_write_file;
  // Relaxed is fine here, since we're forming a release sequence with cmpxchg below.
  const CodeCoverageModule* next = __atomic_load_n(&module_list_head, __ATOMIC_RELAXED);
  do {
    my_module.next = next;
  } while (!__atomic_compare_exchange_n(&module_list_head, &next, &my_module,
                                        /*weak=*/true, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}
}  // namespace android::code_coverage

extern "C" {
static sighandler_t chained_signal_handler = SIG_ERR;

// Declared weak to avoid a circular dependency between libprofile-clang-extras and
// libasync_safe when building with coverage enabled (where libasync_safe depends
// on this module).
[[gnu::weak]] int async_safe_format_log(int priority, const char* tag, const char* fmt, ...)
    __printflike(3, 4);
}

static void llvm_signal_handler([[maybe_unused]] int signum) {
  static bool is_executing = false;
  // Skip doing this if we're already doing it.
  //
  // As for _chained_ signal handlers, ... it's unclear whether it's best to
  // drop this or to chain into the separate handler if a signal is already
  // pending. Probably makes no difference?
  if (__atomic_exchange_n(&is_executing, true, __ATOMIC_RELAXED)) {
    return;
  }

  if (async_safe_format_log) {
    async_safe_format_log(ANDROID_LOG_INFO, "llvm_coverage", "Beginning write of llvm coverage...");
  }
  size_t num_processed = android::code_coverage::dump_all_coverage_data();
  if (async_safe_format_log) {
    async_safe_format_log(ANDROID_LOG_INFO, "llvm_coverage",
                          "llvm coverage write finished! %zu modules processed.", num_processed);
  }
  __atomic_store_n(&is_executing, false, __ATOMIC_RELAXED);

  if (chained_signal_handler != SIG_ERR && chained_signal_handler != SIG_IGN &&
      chained_signal_handler != SIG_DFL) {
    (chained_signal_handler)(signum);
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
  // TODO(pirama): After continuous mode is stable, delete the constructor for
  // continuous mode.
  if (android::code_coverage::kIsContinuousCoverage) {
    return 0;
  }

  android::code_coverage::install_self_in_module_list();
  // Safe to do non-atomically: we can assume that either some module
  // registered this at startup, or we're the first coverage DSO to be
  // `dlopen`ed (which should run constructors under a lock).
  if (android::code_coverage::signal_handler_installed) {
    return 0;
  }
  android::code_coverage::signal_handler_installed = true;

  sighandler_t ret1 = signal(COVERAGE_FLUSH_SIGNAL, llvm_signal_handler);
  if (ret1 == SIG_ERR) {
    return -1;
  }
  chained_signal_handler = ret1;
  return 0;
}
