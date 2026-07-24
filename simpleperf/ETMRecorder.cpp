/*
 * Copyright (C) 2019 The Android Open Source Project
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

#include "ETMRecorder.h"

#include <stdio.h>
#include <sys/sysinfo.h>

#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>

#include <android-base/expected.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>

#include "ETMConstants.h"
#include "environment.h"
#include "event_type.h"

namespace simpleperf {

using android::base::expected;
using android::base::unexpected;

// from coresight_get_trace_id(int cpu) in include/linux/coresight-pmu.h
static int GetTraceId(int cpu) {
  return 0x10 + cpu * 2;
}

template <typename T>
static bool ReadFileValue(const std::filesystem::path& file_path, T* value,
                          bool report_error = true, std::string_view prefix = "") {
  std::string s;
  uint64_t v;
  if (!android::base::ReadFileToString(file_path, &s) || !s.starts_with(prefix) ||
      !android::base::ParseUint(&android::base::Trim(s)[prefix.size()], &v)) {
    if (report_error) {
      LOG(ERROR) << "failed to read " << file_path;
    }
    return false;
  }
  *value = static_cast<T>(v);
  return true;
}

static uint32_t GetBits(uint32_t value, int start, int end) {
  return (value >> start) & ((1U << (end - start + 1)) - 1);
}

int ETMPerCpu::GetMajorVersion() const {
  return GetBits(trcidr1, 8, 11);
}

bool ETMPerCpu::IsContextIDSupported() const {
  return GetBits(trcidr2, 5, 9) >= 4;
}

bool ETMPerCpu::IsTimestampSupported() const {
  return GetBits(trcidr0, 24, 28) > 0;
}

bool ETMPerCpu::IsCycAccSupported() const {
  return GetBits(trcidr0, 7, 7);
}

bool ETMPerCpu::IsRetStackSupported() const {
  return GetBits(trcidr0, 9, 9);
}

bool ETMPerCpu::IsEnabled() const {
  return GetBits(trcauthstatus, 0, 3) == 0xc;
}

ETMRecorder::ETMRecorder(const std::filesystem::path& sysfs_path) : sysfs_path_(sysfs_path) {}

ETMRecorder& ETMRecorder::GetInstance() {
  static ETMRecorder etm;
  return etm;
}

std::unique_ptr<ETMRecorder> ETMRecorder::CreateInstanceForTesting(
    const std::filesystem::path& sysfs_path) {
  return std::unique_ptr<ETMRecorder>(new ETMRecorder(sysfs_path));
}

bool ETMRecorder::IsETMDriverAvailable() {
  std::error_code ec;
  return std::filesystem::is_directory(sysfs_path_, ec);
}

expected<bool, std::string> ETMRecorder::CheckEtmSupport(bool need_etr) {
  if (etm_supported_) {
    if (need_etr && etr_sink_configs_.empty()) {
      return unexpected("can't find etr device, which moves etm data to memory");
    }
    return true;
  }
  if (!IsETMDriverAvailable() || !ReadFileValue(sysfs_path_ / "type", &event_type_, false)) {
    return unexpected("etm event type isn't supported on device");
  }
  if (!ReadEtmInfo()) {
    return unexpected("etm devices are not available");
  }
  for (const auto& p : etm_info_) {
    if (p.second.GetMajorVersion() < 4) {
      return unexpected("etm device version is less than 4.0");
    }
    if (!p.second.IsContextIDSupported()) {
      return unexpected("etm device doesn't support contextID");
    }
    if (!p.second.IsEnabled()) {
      return unexpected("etm device isn't enabled by the bootloader");
    }
  }
  bool has_sink = CheckSinkSupport();
  if (!has_sink || (need_etr && etr_sink_configs_.empty())) {
    // Trigger a manual ETR probe under the following two cases:
    // 1. No ETR or TRBE sinks were found.
    // 2. An ETR sink is required but no ETR sinks were found.
    std::string prop_name = "profcollectd.etr.probe";
    bool res = android::base::SetProperty(prop_name, "1");
    if (!res) {
      LOG(ERROR) << "fails to setprop" << prop_name;
    }
    usleep(200000);  // Wait for 200ms.
    has_sink = CheckSinkSupport();
    if (need_etr && etr_sink_configs_.empty()) {
      return unexpected("can't find etr device, which moves etm data to memory");
    }
  }
  if (!has_sink) {
    return unexpected("can't find etr/trbe device, which moves etm data to memory");
  }
  etm_supported_ = true;
  return true;
}

bool ETMRecorder::ReadEtmInfo() {
  etm_info_.clear();
  int contextid_value;
  use_contextid2_ =
      ReadFileValue(sysfs_path_ / "format/contextid", &contextid_value, false, "config:") &&
      contextid_value == ETM_OPT_CTXTID2;

  std::vector<int> online_cpus = GetOnlineCpus();
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(sysfs_path_, ec)) {
    std::string name = entry.path().filename().string();
    int cpu;
    if (sscanf(name.c_str(), "cpu%d", &cpu) == 1) {
      // We can't read ETM registers for offline cpus. So skip them.
      if (std::find(online_cpus.begin(), online_cpus.end(), cpu) == online_cpus.end()) {
        continue;
      }
      ETMPerCpu& cpu_info = etm_info_[cpu];
      bool success = ReadFileValue(entry.path() / "trcidr/trcidr0", &cpu_info.trcidr0) &&
                     ReadFileValue(entry.path() / "trcidr/trcidr1", &cpu_info.trcidr1) &&
                     ReadFileValue(entry.path() / "trcidr/trcidr2", &cpu_info.trcidr2) &&
                     ReadFileValue(entry.path() / "trcidr/trcidr4", &cpu_info.trcidr4) &&
                     ReadFileValue(entry.path() / "trcidr/trcidr8", &cpu_info.trcidr8) &&
                     ReadFileValue(entry.path() / "mgmt/trcauthstatus", &cpu_info.trcauthstatus);

      if (!ReadFileValue(entry.path() / "mgmt/trcdevarch", &cpu_info.trcdevarch, false)) {
        cpu_info.trcdevarch = 0;
      }
      if (!ReadFileValue(entry.path() / "ts_source", &cpu_info.ts_source, false)) {
        cpu_info.ts_source = -1;
      }
      if (!success) {
        return false;
      }
    }
  }
  return !ec && etm_info_.size() == online_cpus.size();
}

bool ETMRecorder::CheckSinkSupport() {
  trbe_supported_cpus_.clear();
  etr_sink_configs_.clear();
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(sysfs_path_ / "sinks", ec)) {
    std::string name = entry.path().filename().string();
    if (name.find("etr") != std::string::npos) {
      uint32_t etr_sink_config = 0;
      if (ReadFileValue(entry.path(), &etr_sink_config)) {
        etr_sink_configs_[name] = etr_sink_config;
      }
    } else if (name.find("trbe") != std::string::npos) {
      int cpu;
      if (android::base::ParseInt(&name[4], &cpu)) {
        trbe_supported_cpus_.insert(cpu);
      }
    }
  }
  return !trbe_supported_cpus_.empty() || !etr_sink_configs_.empty();
}

static void ParseEtmEventName(std::string_view name_without_mod,
                              std::map<std::string, std::string>& config_map,
                              std::string& etr_name) {
  config_map.clear();
  etr_name.clear();

  // Parse options inside cs-etm/<options>/ (e.g. cs-etm/timestamp=2,cycacc=1/).
  auto first_slash = name_without_mod.find('/');
  if (first_slash != std::string_view::npos) {
    std::string_view rest = name_without_mod.substr(first_slash + 1);
    if (!rest.empty() && rest.back() == '/') {
      rest.remove_suffix(1);
    }
    for (auto token : android::base::Split(std::string(rest), ",")) {
      token = android::base::Trim(token);
      if (token.empty()) {
        continue;
      }
      if (token.starts_with("@")) {
        etr_name = token.substr(1);
        continue;
      }
      size_t eq = token.find('=');
      if (eq != std::string_view::npos) {
        std::string key = android::base::Trim(token.substr(0, eq));
        std::string val = android::base::Trim(token.substr(eq + 1));
        config_map[key] = val;
      } else {
        config_map[std::string(token)] = "1";
      }
    }
  }
}

std::optional<std::string> ETMRecorder::GetEtmEventNameWithConfigs(
    std::string_view event_type_name) {
  bool need_etr = event_type_name.find("etr") != std::string::npos;
  if (auto result = CheckEtmSupport(need_etr); !result.has_value()) {
    LOG(ERROR) << result.error();
    return std::nullopt;
  }

  auto [name_without_mod, modifier] = ExtractModifier(event_type_name);

  std::map<std::string, std::string> config_map;
  std::string etr_name;
  ParseEtmEventName(name_without_mod, config_map, etr_name);

  // Add configs from command-line options if not already specified.
  if (!config_map.contains("contextid") && !config_map.contains("contextid2")) {
    if (use_contextid2_) {
      config_map["contextid2"] = "1";
    } else {
      config_map["contextid"] = "1";
    }
  }

  if (record_timestamp_ && !config_map.contains("timestamp")) {
    if (CheckAllCpus(&ETMPerCpu::IsTimestampSupported)) {
      config_map["timestamp"] = std::to_string(timestamp_interval_);
    }
  }

  if (record_cycles_) {
    if (CheckAllCpus(&ETMPerCpu::IsCycAccSupported)) {
      if (!config_map.contains("cycacc")) {
        config_map["cycacc"] = "1";
      }
      if (cycle_threshold_ && !config_map.contains("cc_threshold")) {
        config_map["cc_threshold"] = std::to_string(cycle_threshold_);
      }
    }
  }

  if (use_retstack_ && !config_map.contains("retstack")) {
    if (CheckAllCpus(&ETMPerCpu::IsRetStackSupported)) {
      config_map["retstack"] = "1";
    } else {
      LOG(WARNING) << "return stack optimization won't be enabled due to unsupported core";
    }
  }

  if (!etr_name.empty() && !config_map.contains("sinkid")) {
    auto it = etr_sink_configs_.find(etr_name);
    if (it != etr_sink_configs_.end()) {
      config_map["sinkid"] = std::format("0x{:x}", it->second);
    } else {
      LOG(ERROR) << "Unable to find etr sink for " << event_type_name;
      return std::nullopt;
    }
  }

  std::vector<std::string> formatted_configs;
  for (const auto& [key, val] : config_map) {
    formatted_configs.push_back(key + "=" + val);
  }

  std::string result = "cs-etm/" + android::base::Join(formatted_configs, ",") + "/";
  if (!modifier.empty()) {
    result += std::string(modifier);
  }
  return result;
}

AuxTraceInfoRecord ETMRecorder::CreateAuxTraceInfoRecord(const EventType& event_type) {
  uint32_t trcconfigr = 0;
  std::string_view name = event_type.name;
  if (name.contains("contextid2")) {
    trcconfigr |= (1U << ETM4_CFG_BIT_VMID) | (1U << ETM4_CFG_BIT_VMID_OPT);
  } else if (name.contains("contextid")) {
    trcconfigr |= 1U << ETM4_CFG_BIT_CTXTID;
  }
  if (name.contains("timestamp")) {
    trcconfigr |= 1U << ETM4_CFG_BIT_TS;
  }
  if (name.contains("cycacc")) {
    trcconfigr |= 1U << ETM4_CFG_BIT_CYCACC;
  }
  if (name.contains("retstack")) {
    trcconfigr |= 1U << ETM4_CFG_BIT_RETSTK;
  }

  AuxTraceInfoRecord::DataType data = {
      .aux_type = AuxTraceInfoRecord::AUX_TYPE_ETM,
      .version = 1,
      .nr_cpu = static_cast<uint32_t>(etm_info_.size()),
      .pmu_type = event_type.type,
  };

  std::vector<AuxTraceInfoRecord::ETEInfo<1>> ete(etm_info_.size());
  size_t pos = 0;
  for (auto& p : etm_info_) {
    auto& e = ete[pos++];
    if (p.second.trcdevarch == 0) {
      e.magic = AuxTraceInfoRecord::MAGIC_ETM4;
      e.nrtrcparams = sizeof(AuxTraceInfoRecord::ETM4Info<1>) / sizeof(uint64_t) - 3;
    } else {
      e.magic = AuxTraceInfoRecord::MAGIC_ETE;
      e.nrtrcparams = sizeof(AuxTraceInfoRecord::ETEInfo<1>) / sizeof(uint64_t) - 3;
    }
    e.cpu = p.first;
    e.trcconfigr = trcconfigr;
    e.trctraceidr = GetTraceId(p.first);
    e.trcidr0 = p.second.trcidr0;
    e.trcidr1 = p.second.trcidr1;
    e.trcidr2 = p.second.trcidr2;
    e.trcidr8 = p.second.trcidr8;
    e.trcauthstatus = p.second.trcauthstatus;
    e.trcdevarch = p.second.trcdevarch;
    e.optional_fields[0] = p.second.ts_source;
  }
  return AuxTraceInfoRecord(data, ete);
}

size_t ETMRecorder::GetAddrFilterPairs() {
  CHECK(etm_supported_);
  size_t min_pairs = std::numeric_limits<size_t>::max();
  for (auto& p : etm_info_) {
    min_pairs = std::min<size_t>(min_pairs, GetBits(p.second.trcidr4, 0, 3));
  }
  if (min_pairs > 0) {
    --min_pairs;  // One pair is used by the kernel to set default addr filter.
  }
  return min_pairs;
}

void ETMRecorder::SetRecordTimestamp(bool record) {
  record_timestamp_ = record;
}

void ETMRecorder::SetTimestampInterval(size_t interval) {
  timestamp_interval_ = interval;
}

void ETMRecorder::SetRecordCycles(bool record) {
  record_cycles_ = record;
}

void ETMRecorder::SetCycleThreshold(size_t threshold) {
  cycle_threshold_ = threshold;
}

void ETMRecorder::SetUseRetStack(bool use) {
  use_retstack_ = use;
}

}  // namespace simpleperf
