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

#include <charconv>
#include <string_view>

#include <android-base/logging.h>

#include "perf_event.h"  // For PERF_SAMPLE_REGS_ABI_32 and PERF_SAMPLE_REGS_ABI_64.

namespace simpleperf {

enum class ArchType : int {
  X86_32 = 0,
  X86_64,
  ARM,
  ARM64,
  RISCV64,
  UNSUPPORTED,
};

constexpr ArchType GetTargetArch() {
#if defined(__i386__)
  return ArchType::X86_32;
#elif defined(__x86_64__)
  return ArchType::X86_64;
#elif defined(__aarch64__)
  return ArchType::ARM64;
#elif defined(__arm__)
  return ArchType::ARM;
#elif defined(__riscv)
  return ArchType::RISCV64;
#else
  return ArchType::UNSUPPORTED;
#endif
}

constexpr std::string_view GetArchString(ArchType arch) {
  switch (arch) {
    case ArchType::X86_32:
      return "x86";
    case ArchType::X86_64:
      return "x86_64";
    case ArchType::ARM64:
      return "arm64";
    case ArchType::ARM:
      return "arm";
    case ArchType::RISCV64:
      return "riscv64";
    case ArchType::UNSUPPORTED:
    default:
      return "unknown";
  }
}

constexpr ArchType GetArchForAbi(ArchType machine_arch, int abi) {
  if (abi == PERF_SAMPLE_REGS_ABI_32) {
    if (machine_arch == ArchType::X86_64) {
      return ArchType::X86_32;
    }
    if (machine_arch == ArchType::ARM64) {
      return ArchType::ARM;
    }
  } else if (abi == PERF_SAMPLE_REGS_ABI_64) {
    if (machine_arch == ArchType::X86_32) {
      return ArchType::X86_64;
    }
    if (machine_arch == ArchType::ARM) {
      return ArchType::ARM64;
    }
  }
  return machine_arch;
}

constexpr ArchType GetArchType(std::string_view arch) {
  if (arch == "x86" || arch == "i686") {
    return ArchType::X86_32;
  }
  if (arch == "x86_64") {
    return ArchType::X86_64;
  }
  if (arch == "riscv64") {
    return ArchType::RISCV64;
  }
  if (arch == "aarch64") {
    return ArchType::ARM64;
  }

  if (arch.starts_with("arm")) {
    // If arch is "armv8l", it is likely that we are using a 32-bit simpleperf
    // binary on a aarch64 device. In this case, the profiling environment is
    // ArchType::ARM64, because the kernel is aarch64.
    if (arch.size() > 4 && arch[3] == 'v') {
      int version;
      auto [ptr, ec] = std::from_chars(arch.data() + 4, arch.data() + arch.size(), version);
      if (ec != std::errc()) {
        LOG(ERROR) << "unsupported arch version: " << arch;
        return ArchType::UNSUPPORTED;
      } else if (version >= 8) {
        return ArchType::ARM64;
      }
    }
    return ArchType::ARM;
  }
  LOG(ERROR) << "unsupported arch: " << arch;
  return ArchType::UNSUPPORTED;
}

class ScopedCurrentArch {
 public:
  explicit ScopedCurrentArch(ArchType arch) : saved_arch(current_arch) { current_arch = arch; }
  ~ScopedCurrentArch() { current_arch = saved_arch; }
  static ArchType GetCurrentArch() { return current_arch; }

 private:
  ArchType saved_arch;
  static ArchType current_arch;
};

}  // namespace simpleperf
