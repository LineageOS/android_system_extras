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

#ifndef SIMPLE_PERF_EVENT_H_
#define SIMPLE_PERF_EVENT_H_

#include <stdint.h>
#include <strings.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "perf_event.h"

namespace simpleperf {

inline constexpr std::string_view kETMEventName = "cs-etm";
inline constexpr std::string_view kETMDefaultDeviceName = "cs_etm";

constexpr bool IsEtmEventName(std::string_view name) {
  return name.starts_with(kETMEventName) || name.starts_with(kETMDefaultDeviceName);
}

inline constexpr std::string_view kSPEEventName = "arm_spe";
inline constexpr std::string_view kSPEDefaultDeviceName = "arm_spe_0";

constexpr bool IsSpeEventName(std::string_view name) {
  return name.starts_with(kSPEEventName);
}

struct EventTypeConfig {
  uint64_t config = 0;
  uint64_t config1 = 0;
  uint64_t config2 = 0;
  uint64_t config3 = 0;
  uint64_t config4 = 0;

  EventTypeConfig& operator|=(const EventTypeConfig& other) {
    config |= other.config;
    config1 |= other.config1;
    config2 |= other.config2;
    config3 |= other.config3;
    config4 |= other.config4;
    return *this;
  }

  bool SetAttr(std::string_view attr, uint64_t val) {
    if (attr == "config") {
      config |= val;
    } else if (attr == "config1") {
      config1 |= val;
    } else if (attr == "config2") {
      config2 |= val;
    } else if (attr == "config3") {
      config3 |= val;
    } else if (attr == "config4") {
      config4 |= val;
    } else {
      return false;
    }
    return true;
  }
};

// EventType represents one type of event, like cpu_cycle_event, cache_misses_event.
// The user knows one event type by its name, and the kernel knows one event type by its
// (type, config) pair. EventType connects the two representations, and tells the user if
// the event type is supported by the kernel.

struct EventType {
  EventType(std::string_view name, uint32_t type, uint64_t config, uint64_t config1,
            uint64_t config2, uint64_t config3, uint64_t config4, std::string_view description,
            std::string_view limited_arch)
      : name(name),
        type(type),
        config(config),
        config1(config1),
        config2(config2),
        config3(config3),
        config4(config4),
        description(description),
        limited_arch(limited_arch) {}

  EventType(std::string_view name, uint32_t type, const EventTypeConfig& cfg,
            std::string_view description, std::string_view limited_arch)
      : EventType(name, type, cfg.config, cfg.config1, cfg.config2, cfg.config3, cfg.config4,
                  description, limited_arch) {}

  EventType() = default;

  bool operator<(const EventType& other) const {
    return strcasecmp(name.c_str(), other.name.c_str()) < 0;
  }

  bool IsPmuEvent() const { return name.find('/') != std::string::npos && !IsEtmEvent(); }
  bool IsEtmEvent() const { return IsEtmEventName(name); }
  bool IsSpeEvent() const { return IsSpeEventName(name); }
  bool IsHardwareEvent() const {
    return type == PERF_TYPE_HARDWARE || type == PERF_TYPE_HW_CACHE || type == PERF_TYPE_RAW;
  }
  bool IsTracepointEvent() const { return type == PERF_TYPE_TRACEPOINT; }
  bool SupportsExtensionRegs() const;
  bool MatchAttr(const perf_event_attr& attr) const;

  std::vector<int> GetPmuCpumask() const;
  uint64_t GetIntelAtomCpuConfig() const;

  std::string name;
  uint32_t type = 0;
  uint64_t config = 0;
  uint64_t config1 = 0;
  uint64_t config2 = 0;
  uint64_t config3 = 0;
  uint64_t config4 = 0;
  std::string description;
  std::string limited_arch;
};

// Used to temporarily change event types returned by GetAllEventTypes().
class ScopedEventTypes {
 public:
  static std::string BuildString(const std::vector<const EventType*>& event_types);

  ScopedEventTypes(const std::string& event_type_str);
  ~ScopedEventTypes();
};

struct EventTypeAndModifier {
  std::string name;
  EventType event_type;
  std::string modifier;
  bool exclude_user;
  bool exclude_kernel;
  bool exclude_hv;
  bool exclude_host;
  bool exclude_guest;
  int precise_ip : 2;

  EventTypeAndModifier()
      : exclude_user(false),
        exclude_kernel(false),
        exclude_hv(false),
        exclude_host(false),
        exclude_guest(false),
        precise_ip(0) {}
};

enum class EventFinderType;
class EventTypeFinder;
class RawTypeFinder;
class TracepointSystemFinder;

class EventTypeManager {
 public:
  static EventTypeManager& Instance() { return instance_; }
  ~EventTypeManager();

  bool ReadTracepointsFromFile(const std::string& filepath);
  bool WriteTracepointsToFile(const std::string& filepath);

  // Iterate through all event types, and stop when callback returns false.
  bool ForEachType(const std::function<bool(const EventType&)>& callback);
  const EventType* FindType(const std::string& name);
  const EventType* AddRawType(const std::string& name);
  void RemoveProbeType(const std::string& name);
  const EventTypeFinder* GetScopedFinder() { return scoped_finder_.get(); }
  void SetScopedFinder(std::unique_ptr<EventTypeFinder>&& finder);

 private:
  EventTypeManager();
  std::unique_ptr<EventTypeFinder>& GetFinder(EventFinderType type);
  RawTypeFinder& GetRawTypeFinder();
  TracepointSystemFinder& GetTracepointSystemFinder();

  static EventTypeManager instance_;

  std::vector<std::unique_ptr<EventTypeFinder>> type_finders_;
  std::unique_ptr<EventTypeFinder> scoped_finder_;
};

const EventType* FindEventTypeByName(const std::string& name, bool report_error = true);
std::pair<std::string_view, std::string_view> ExtractModifier(std::string_view event_type_str);
std::unique_ptr<EventTypeAndModifier> ParseEventType(const std::string& event_type_str);
bool IsSpeEventType(const perf_event_attr& attr);
std::string GetEventModifier(const perf_event_attr& attr);

}  // namespace simpleperf

#endif  // SIMPLE_PERF_EVENT_H_
