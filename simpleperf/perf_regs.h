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

#ifndef SIMPLE_PERF_PERF_REGS_H_
#define SIMPLE_PERF_PERF_REGS_H_

#include <stdint.h>
#include <array>
#include <string_view>

#include "perf_arch.h"
#include "perf_regs-inl.h"

namespace simpleperf {

constexpr std::string_view GetRegName(size_t regno, ArchType arch) {
  // Cast regno to int type to avoid -Werror=type-limits.
  int reg = static_cast<int>(regno);
  switch (arch) {
    case ArchType::X86_64: {
      auto reg_name = GetX86_64RegName(reg);
      if (!reg_name.empty()) {
        return reg_name;
      }
      FALLTHROUGH_INTENDED;
    }
    case ArchType::X86_32: {
      auto reg_name = GetX86RegName(reg);
      CHECK(!reg_name.empty()) << "unknown reg " << reg;
      return reg_name;
    }
    case ArchType::ARM: {
      auto reg_name = GetArmRegName(reg);
      if (!reg_name.empty()) {
        return reg_name;
      }
      FALLTHROUGH_INTENDED;
    }
    case ArchType::ARM64: {
      auto reg_name = GetArm64RegName(reg);
      CHECK(!reg_name.empty()) << "unknown reg " << reg;
      return reg_name;
    }
    case ArchType::RISCV64: {
      auto reg_name = GetRiscV64RegName(reg);
      CHECK(!reg_name.empty()) << "unknown reg " << reg;
      return reg_name;
    }
    case ArchType::UNSUPPORTED:
    default:
      return "unknown";
  }
}

struct RegSet {
  ArchType arch;
  // For each setting bit in valid_mask, there is a valid reg value in data[].
  uint64_t valid_mask;
  // Stores reg values. Values for invalid regs are 0.
  std::array<uint64_t, 64> data = {0};

  RegSet(int abi, uint64_t valid_mask, const uint64_t* valid_regs);

  bool GetRegValue(size_t regno, uint64_t* value) const;
  bool GetSpRegValue(uint64_t* value) const;
  bool GetIpRegValue(uint64_t* value) const;
};

uint64_t GetSupportedRegMask(ArchType arch, bool supports_ext_regs);

}  // namespace simpleperf

#endif  // SIMPLE_PERF_PERF_REGS_H_
