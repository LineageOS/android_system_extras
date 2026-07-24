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

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "event_type.h"

namespace simpleperf {

enum class EventFinderType {
  BUILTIN,
  TRACEPOINT_STRING,
  TRACEPOINT_SYSTEM,
  PMU,
  ETM,
  SPE,
  RAW,
  SCOPED,
};

class EventTypeFinder {
 public:
  EventTypeFinder(EventFinderType type) : finder_type_(type) {}
  virtual ~EventTypeFinder() {}

  EventFinderType GetFinderType() const { return finder_type_; }

  const std::set<EventType>& GetTypes() {
    if (!loaded_) {
      loaded_ = true;
      LoadTypes();
    }
    return types_;
  }

  virtual const EventType* FindType(const std::string& name) {
    const auto& types = GetTypes();
    auto it = types.find(EventType(name, 0, 0, 0, 0, 0, 0, "", ""));
    if (it != types.end()) {
      return &*it;
    }
    return nullptr;
  }

 protected:
  virtual void LoadTypes() = 0;

  const EventFinderType finder_type_;
  std::set<EventType> types_;
  bool loaded_ = false;
};

struct EventFormat;

// PMUTypeFinder dynamically resolves perf event types defined in kernel PMU sysfs.
//
// Kernel PMU Sysfs Directory Structure:
// /sys/bus/event_source/devices/<pmu_name>/
//   ├── type                 : Contains the PMU type ID (e.g., 4, 18, 20).
//   ├── format/              : Bitfield layout definitions for perf_event_attr config registers.
//   │   ├── <format1>        : Field specifier, e.g., "config:0-7" or "config1:12".
//   │   └── <format2>        : e.g., "config2:0-15".
//   └── events/              : Predefined PMU events.
//       ├── <event1>         : e.g., "event=0x11".
//       └── <event2>         : e.g., "event=0x01,filter_enable=1".
//
// Generated Event Types:
// 1. LoadTypes() extracts static templates for `simpleperf list`:
//    - Predefined events: "<pmu_name>/<event_name>/"
//    - Parameterized templates: "<pmu_name>/<format_name>=<value>/"
// 2. FindType() dynamically parses full event expressions:
//    - Expression syntax: "<pmu_name>/<term1>,<term2>,.../"
//    - Terms can be predefined event names or "format=value" assignments.
//    - Bitfields are masked and shifted into config registers.
//
// Linux Kernel PMU Sysfs Reference:
// - Event ABI documentation:
//   https://github.com/torvalds/linux/blob/master/Documentation/ABI/testing/sysfs-bus-event_source-devices-events
// - Format ABI documentation:
//   https://github.com/torvalds/linux/blob/master/Documentation/ABI/testing/sysfs-bus-event_source-devices-format
class PMUTypeFinder : public EventTypeFinder {
 public:
  explicit PMUTypeFinder(std::filesystem::path sysfs_path = "/sys/bus/event_source/devices/")
      : EventTypeFinder(EventFinderType::PMU), sysfs_path_(std::move(sysfs_path)) {}

  const EventType* FindType(const std::string& name) override;

 protected:
  void LoadTypes() override;

 private:
  std::optional<EventTypeConfig> MakeEventConfig(const std::string& event_str,
                                                 const std::vector<EventFormat>& formats);
  void AddPmuAliasEventTypes(const std::string& alias_name, const std::string& default_device_name,
                             uint32_t type_id, const std::string& description,
                             const std::string& limited_arch);
  void AddSpePmuAliasEventTypes(uint32_t spe_type);
  void AddEtmPmuAliasEventTypes(uint32_t etm_type);
  std::string GetSysfsPmuName(const std::string& pmu_name) const;

  std::filesystem::path sysfs_path_;
  std::unordered_map<std::string, uint32_t> pmu_type_ids_;
};

// Extracts event_type_name and modifier from an event_type_str.
// Returns a pair of {event_type_name, modifier}.
// Supports colon syntax ("cpu-cycles:u") and PMU trailing slash syntax ("pmu/event/u").
static inline std::pair<std::string_view, std::string_view> ExtractModifier(
    std::string_view event_type_str) {
  constexpr std::string_view modifier_characters = "ukhGHp";

  size_t colon_pos = event_type_str.rfind(':');
  if (colon_pos != std::string_view::npos && colon_pos < event_type_str.size() - 1) {
    std::string_view mod = event_type_str.substr(colon_pos + 1);
    if (!mod.empty() && mod.find_first_not_of(modifier_characters) == std::string_view::npos) {
      return {event_type_str.substr(0, colon_pos), mod};
    }
  }

  size_t slash_pos = event_type_str.rfind('/');
  // slash_pos > event_type_str.find('/') ensures at least two slashes are present
  // (e.g. "pmu/event/u"), distinguishing PMU event syntax from single-slash paths.
  if (slash_pos != std::string_view::npos && slash_pos < event_type_str.size() - 1 &&
      slash_pos > event_type_str.find('/')) {
    std::string_view mod = event_type_str.substr(slash_pos + 1);
    if (!mod.empty() && mod.find_first_not_of(modifier_characters) == std::string_view::npos) {
      return {event_type_str.substr(0, slash_pos + 1), mod};
    }
  }

  return {event_type_str, ""};
}

}  // namespace simpleperf
