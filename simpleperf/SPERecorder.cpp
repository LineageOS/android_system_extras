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

#include <stdio.h>
#include <filesystem>
#include <format>

#include <string>

#include <android-base/expected.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>

#include "SPERecorder.h"
#include "environment.h"

namespace simpleperf {

constexpr std::string_view DEVICES_DIR = "/sys/bus/event_source/devices/";
constexpr uint64_t ARM_SPE_HEADER_VERSION = 1;

SPERecorder& SPERecorder::GetInstance() {
  static SPERecorder spe;
  return spe;
}

void SPERecorder::ReadSpeMidrInfo(const std::vector<int>& cpus) {
  spe_midr_info_.clear();
  std::vector<int> online_cpus = GetOnlineCpus();
  for (auto cpu : online_cpus) {
    uint64_t midr_val = 0;
    std::string s;
    bool spe_enabled = std::find(cpus.begin(), cpus.end(), cpu) != cpus.end();
    const std::filesystem::path midr_path = std::filesystem::path("/sys/devices/system/cpu") /
                                            std::format("cpu{}", cpu) /
                                            "regs/identification/midr_el1";
    if (!android::base::ReadFileToString(midr_path, &s) ||
        !android::base::ParseUint(android::base::Trim(s), &midr_val)) {
      LOG(ERROR) << "SPE: CPU " << cpu << " MIDR path file read error; file path: " << midr_path;
      continue;
    }
    spe_midr_info_.push_back({cpu, spe_enabled, midr_val});
  }
}

AuxTraceInfoRecord SPERecorder::CreateAuxTraceInfoRecord(const EventType& event_type) {
  AuxTraceInfoRecord::DataType data;
  memset(&data, 0, sizeof(data));
  data.aux_type = AuxTraceInfoRecord::AUX_TYPE_SPE;
  data.version = ARM_SPE_HEADER_VERSION;
  data.nr_cpu = spe_midr_info_.size();
  data.pmu_type = event_type.type;
  std::vector<AuxTraceInfoRecord::SPEInfo> spe(spe_midr_info_.size());
  size_t pos = 0;
  uint64_t cap_min_ival = GetMinInterval();
  for (auto& p : spe_midr_info_) {
    auto& e = spe[pos++];
    e.magic = AuxTraceInfoRecord::MAGIC_SPE;
    e.cpu = p.cpu;
    e.cpu_midr = p.midr_val;
    if (p.spe_enabled) {
      e.enabled = 1;
      e.cap_min_ival = cap_min_ival;
    } else {
      e.enabled = 0;
      e.cap_min_ival = 0;
    }
  }
  return AuxTraceInfoRecord(data, spe);
}

uint64_t SPERecorder::GetMinInterval() {
  uint64_t cap_min_ival = 0;
  std::string min_interval;
  std::filesystem::path path =
      std::filesystem::path(DEVICES_DIR) / kSPEDefaultDeviceName / "caps/min_interval";
  if (!android::base::ReadFileToString(path, &min_interval) ||
      !android::base::ParseUint(android::base::Trim(min_interval), &cap_min_ival)) {
    LOG(ERROR) << "Failed to read min interval from sysfs on path " << path;
  }
  return cap_min_ival;
}

}  // namespace simpleperf
