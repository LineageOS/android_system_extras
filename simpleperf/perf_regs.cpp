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

#include "perf_regs.h"

#if defined(__linux__) && defined(__aarch64__)
#include <sys/auxv.h>
#endif

// Standard ARM architectural bit positions
#ifndef HWCAP_SVE
#define HWCAP_SVE (1 << 22)
#endif

#ifndef HWCAP2_SVE2
#define HWCAP2_SVE2 (1 << 1)
#endif

namespace {

constexpr uint64_t SampleRegMask(uint64_t regno) {
  return (1ULL << regno);
}

constexpr uint64_t GetFullMask(uint64_t reg_count) {
  return SampleRegMask(reg_count) - 1;
}

inline bool SystemCanUseVgReg() {
  static const bool supported = []() {
#if defined(__linux__) && defined(__aarch64__)
    uint64_t hwcaps = getauxval(AT_HWCAP);
    uint64_t hwcaps2 = getauxval(AT_HWCAP2);
    return (hwcaps2 & HWCAP2_SVE2) || (hwcaps & HWCAP_SVE);
#else
    return false;
#endif
  }();
  return supported;
}

}  // namespace

namespace simpleperf {

uint64_t GetSupportedRegMask(ArchType arch, bool supports_ext_regs) {
  switch (arch) {
    case ArchType::X86_32: {
      uint64_t mask = GetFullMask(PERF_REG_X86_32_MAX);
      uint64_t exclude = SampleRegMask(PERF_REG_X86_DS) | SampleRegMask(PERF_REG_X86_ES) |
                         SampleRegMask(PERF_REG_X86_FS) | SampleRegMask(PERF_REG_X86_GS);
      return mask & ~exclude;
    }
    case ArchType::X86_64: {
      uint64_t mask = GetFullMask(PERF_REG_X86_64_MAX);
      uint64_t exclude = SampleRegMask(PERF_REG_X86_DS) | SampleRegMask(PERF_REG_X86_ES) |
                         SampleRegMask(PERF_REG_X86_FS) | SampleRegMask(PERF_REG_X86_GS);
      return mask & ~exclude;
    }
    case ArchType::ARM:
      return GetFullMask(PERF_REG_ARM_MAX);
    case ArchType::ARM64: {
      uint64_t mask = GetFullMask(PERF_REG_ARM64_MAX);
      if (SystemCanUseVgReg() && supports_ext_regs) {
        mask |= SampleRegMask(PERF_REG_ARM64_VG);
      }
      return mask;
    }
    case ArchType::RISCV64:
      return GetFullMask(PERF_REG_RISCV_MAX);
    case ArchType::UNSUPPORTED:
    default:
      return 0;
  }
  return 0;
}

RegSet::RegSet(int abi, uint64_t valid_mask, const uint64_t* valid_regs) : valid_mask(valid_mask) {
  arch = GetArchForAbi(ScopedCurrentArch::GetCurrentArch(), abi);
  for (int i = 0, j = 0; i < 64; ++i) {
    if ((valid_mask >> i) & 1) {
      data[i] = valid_regs[j++];
    }
  }
  if (ScopedCurrentArch::GetCurrentArch() == ArchType::ARM64 && abi == PERF_SAMPLE_REGS_ABI_32) {
    // The kernel dumps arm64 regs, but we need arm regs. So map arm64 regs into arm regs.
    data[PERF_REG_ARM_PC] = data[PERF_REG_ARM64_PC];
  }
}

bool RegSet::GetRegValue(size_t regno, uint64_t* value) const {
  CHECK_LT(regno, 64U);
  if ((valid_mask >> regno) & 1) {
    *value = data[regno];
    return true;
  }
  return false;
}

bool RegSet::GetSpRegValue(uint64_t* value) const {
  size_t regno;
  switch (arch) {
    case ArchType::X86_32:
      regno = PERF_REG_X86_SP;
      break;
    case ArchType::X86_64:
      regno = PERF_REG_X86_SP;
      break;
    case ArchType::ARM:
      regno = PERF_REG_ARM_SP;
      break;
    case ArchType::ARM64:
      regno = PERF_REG_ARM64_SP;
      break;
    case ArchType::RISCV64:
      regno = PERF_REG_RISCV_SP;
      break;
    default:
      return false;
  }
  return GetRegValue(regno, value);
}

bool RegSet::GetIpRegValue(uint64_t* value) const {
  size_t regno;
  switch (arch) {
    case ArchType::X86_64:
    case ArchType::X86_32:
      regno = PERF_REG_X86_IP;
      break;
    case ArchType::ARM:
      regno = PERF_REG_ARM_PC;
      break;
    case ArchType::ARM64:
      regno = PERF_REG_ARM64_PC;
      break;
    case ArchType::RISCV64:
      regno = PERF_REG_RISCV_PC;
      break;
    default:
      return false;
  }
  return GetRegValue(regno, value);
}

}  // namespace simpleperf
