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

#include <string.h>

#include <android-base/logging.h>
#include <android-base/stringprintf.h>
#include <android-base/strings.h>

namespace simpleperf {

uint64_t GetSupportedRegMask(ArchType arch) {
  switch (arch) {
    case ArchType::X86_32:
      return ((1ULL << PERF_REG_X86_32_MAX) - 1) & ~(1ULL << PERF_REG_X86_DS) &
             ~(1ULL << PERF_REG_X86_ES) & ~(1ULL << PERF_REG_X86_FS) & ~(1ULL << PERF_REG_X86_GS);
    case ArchType::X86_64:
      return (((1ULL << PERF_REG_X86_64_MAX) - 1) & ~(1ULL << PERF_REG_X86_DS) &
              ~(1ULL << PERF_REG_X86_ES) & ~(1ULL << PERF_REG_X86_FS) & ~(1ULL << PERF_REG_X86_GS));
    case ArchType::ARM:
      return ((1ULL << PERF_REG_ARM_MAX) - 1);
    case ArchType::ARM64:
      return ((1ULL << PERF_REG_ARM64_MAX) - 1);
    case ArchType::RISCV64:
      return ((1ULL << PERF_REG_RISCV_MAX) - 1);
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
