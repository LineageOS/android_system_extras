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

#if defined(USE_BIONIC_UAPI_HEADERS)
#include <uapi/asm-arm/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#include <uapi/asm-x86/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#include <uapi/asm-riscv/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#define perf_event_arm_regs perf_event_arm64_regs
#include <uapi/asm-arm64/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#else
#include <asm-arm/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#include <asm-x86/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#include <asm-riscv/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#define perf_event_arm_regs perf_event_arm64_regs
#include <asm-arm64/asm/perf_regs.h>
#undef PERF_REG_EXTENDED_MASK
#endif

#include <array>
#include <string_view>
#include <utility>

#include <android-base/logging.h>

namespace {

using RegEntry = std::pair<int, std::string_view>;

constexpr std::array<RegEntry, 31> riscv64_regs = {
    RegEntry{PERF_REG_RISCV_PC, "pc"}, {PERF_REG_RISCV_RA, "ra"},   {PERF_REG_RISCV_SP, "sp"},
    {PERF_REG_RISCV_GP, "gp"},         {PERF_REG_RISCV_TP, "tp"},   {PERF_REG_RISCV_A0, "a0"},
    {PERF_REG_RISCV_A1, "a1"},         {PERF_REG_RISCV_A2, "a2"},   {PERF_REG_RISCV_A3, "a3"},
    {PERF_REG_RISCV_A4, "a4"},         {PERF_REG_RISCV_A5, "a5"},   {PERF_REG_RISCV_A6, "a6"},
    {PERF_REG_RISCV_A7, "a7"},         {PERF_REG_RISCV_S0, "s0"},   {PERF_REG_RISCV_S2, "s2"},
    {PERF_REG_RISCV_S3, "s3"},         {PERF_REG_RISCV_S4, "s4"},   {PERF_REG_RISCV_S5, "s5"},
    {PERF_REG_RISCV_S6, "s6"},         {PERF_REG_RISCV_S7, "s7"},   {PERF_REG_RISCV_S8, "s8"},
    {PERF_REG_RISCV_S9, "s9"},         {PERF_REG_RISCV_S10, "s10"}, {PERF_REG_RISCV_S11, "s11"},
    {PERF_REG_RISCV_T0, "t0"},         {PERF_REG_RISCV_T1, "t1"},   {PERF_REG_RISCV_T2, "t2"},
    {PERF_REG_RISCV_T3, "t3"},         {PERF_REG_RISCV_T4, "t4"},   {PERF_REG_RISCV_T5, "t5"},
    {PERF_REG_RISCV_T6, "t6"},
};

constexpr std::array<RegEntry, 4> arm64_regs = {
    RegEntry{PERF_REG_ARM64_LR, "lr"},
    {PERF_REG_ARM64_SP, "sp"},
    {PERF_REG_ARM64_PC, "pc"},
    {PERF_REG_ARM64_VG, "vg"},
};

constexpr std::array<RegEntry, 5> arm_regs = {
    RegEntry{PERF_REG_ARM_FP, "fp"}, {PERF_REG_ARM_IP, "ip"}, {PERF_REG_ARM_SP, "sp"},
    {PERF_REG_ARM_LR, "lr"},         {PERF_REG_ARM_PC, "pc"},
};

constexpr std::array<RegEntry, 16> x86_regs = {
    RegEntry{PERF_REG_X86_AX, "ax"}, {PERF_REG_X86_BX, "bx"}, {PERF_REG_X86_CX, "cx"},
    {PERF_REG_X86_DX, "dx"},         {PERF_REG_X86_SI, "si"}, {PERF_REG_X86_DI, "di"},
    {PERF_REG_X86_BP, "bp"},         {PERF_REG_X86_SP, "sp"}, {PERF_REG_X86_IP, "ip"},
    {PERF_REG_X86_FLAGS, "flags"},   {PERF_REG_X86_CS, "cs"}, {PERF_REG_X86_SS, "ss"},
    {PERF_REG_X86_DS, "ds"},         {PERF_REG_X86_ES, "es"}, {PERF_REG_X86_FS, "fs"},
    {PERF_REG_X86_GS, "gs"},
};

constexpr std::array<std::string_view, 8> x86_64_r_regs = {
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15",
};

constexpr std::array<std::string_view, 11> arm32_r_regs = {
    "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10",
};

constexpr std::array<std::string_view, 30> arm64_x_regs = {
    "x0",  "x1",  "x2",  "x3",  "x4",  "x5",  "x6",  "x7",  "x8",  "x9",
    "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", "x19",
    "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x29",
};

// A simple helper to find a name in a "dictionary" style array
template <size_t N>
constexpr std::string_view FindName(const std::array<RegEntry, N>& map, int reg) {
  for (const auto& [id, name] : map) {
    if (id == reg) return name;
  }
  return "";
}

}  // namespace

namespace simpleperf {

constexpr std::string_view GetX86_64RegName(int reg) {
  if (reg >= PERF_REG_X86_R8 && reg <= PERF_REG_X86_R15) {
    return x86_64_r_regs[reg - PERF_REG_X86_R8];
  }
  return "";
}

constexpr std::string_view GetX86RegName(int reg) {
  return FindName(x86_regs, reg);
}

constexpr std::string_view GetArmRegName(int reg) {
  if (reg >= PERF_REG_ARM_R0 && reg <= PERF_REG_ARM_R10) {
    return arm32_r_regs[reg - PERF_REG_ARM_R0];
  }
  return FindName(arm_regs, reg);
}

constexpr std::string_view GetArm64RegName(int reg) {
  if (reg >= PERF_REG_ARM64_X0 && reg <= PERF_REG_ARM64_X29) {
    return arm64_x_regs[reg - PERF_REG_ARM64_X0];
  }
  return FindName(arm64_regs, reg);
}

constexpr std::string_view GetRiscV64RegName(int reg) {
  return FindName(riscv64_regs, reg);
}

}  // namespace simpleperf
