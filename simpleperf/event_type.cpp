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

#include "event_type.h"
#include "event_type_impl.h"

#include <inttypes.h>
#include <unistd.h>
#include <string>
#include <vector>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>

#include "ETMRecorder.h"
#include "SPERecorder.h"
#include "environment.h"
#include "event_attr.h"
#include "event_selection_set.h"
#include "utils/cpu_thread_utils.h"
#include "utils/file_io_utils.h"

namespace simpleperf {

struct EventFormat {
  EventFormat(const std::string& name, const std::string& attr, int shift_start, int shift_end)
      : name(name), attr(attr), shift_start(shift_start), shift_end(shift_end) {
    if (this->shift_start > this->shift_end) {
      std::swap(this->shift_start, this->shift_end);
    }
    if (this->shift_start < 0 || this->shift_start >= 64 || this->shift_end < 0 ||
        this->shift_end >= 64) {
      this->shift_start = 0;
      this->shift_end = 0;
    }
    int bits = this->shift_end - this->shift_start + 1;
    mask = (bits >= 64) ? ~0ULL : ((1ULL << bits) - 1);
  }

  uint64_t MakeValue(uint64_t val) const { return (val & mask) << shift_start; }

  std::string name;
  std::string attr;
  int shift_start = 0;
  int shift_end = 0;
  uint64_t mask = 0;
};

void LoadBuiltinEventTypes(std::set<EventType>&);

static std::vector<EventFormat> ParseEventFormats(const std::string& evtdev_path) {
  std::vector<EventFormat> v;
  std::string formats_dirname = evtdev_path + "/format/";
  for (const auto& format_name : GetEntriesInDir(formats_dirname)) {
    std::string format_path = formats_dirname + format_name;
    std::string format_content;
    if (!android::base::ReadFileToString(format_path, &format_content)) {
      continue;
    }
    // format files look like below:
    //   # cat armv8_pmuv3/format/event
    //   config:0-15
    char attr_name[64];
    int start = 0, end = 0;
    if (sscanf(format_content.c_str(), " %63[^:]:%d-%d", attr_name, &start, &end) == 3) {
      v.emplace_back(format_name, attr_name, start, end);
    } else if (sscanf(format_content.c_str(), " %63[^:]:%d", attr_name, &start) == 2) {
      v.emplace_back(format_name, attr_name, start, start);
    } else {
      LOG(DEBUG) << "Invalid or unsupported format; name:" << format_name
                 << " content: " << format_content;
    }
  }
  return v;
}

class BuiltinTypeFinder : public EventTypeFinder {
 public:
  BuiltinTypeFinder() : EventTypeFinder(EventFinderType::BUILTIN) {}

 protected:
  void LoadTypes() override { LoadBuiltinEventTypes(types_); }
};

class TracepointStringFinder : public EventTypeFinder {
 public:
  TracepointStringFinder(std::string&& s)
      : EventTypeFinder(EventFinderType::TRACEPOINT_STRING), s_(std::move(s)) {}

 protected:
  void LoadTypes() override {
    for (const auto& line : android::base::Split(s_, "\n")) {
      std::string str = android::base::Trim(line);
      if (str.empty()) {
        continue;
      }
      std::vector<std::string> items = android::base::Split(str, " ");
      CHECK_EQ(items.size(), 2u);
      std::string event_name = items[0];
      uint64_t id;
      CHECK(android::base::ParseUint(items[1].c_str(), &id));
      types_.emplace(event_name, PERF_TYPE_TRACEPOINT, id, 0, 0, "", "");
    }
  }

 private:
  const std::string s_;
};

class TracepointSystemFinder : public EventTypeFinder {
 public:
  TracepointSystemFinder() : EventTypeFinder(EventFinderType::TRACEPOINT_SYSTEM) {}

  const EventType* FindType(const std::string& name) override {
    if (auto it = types_.find(EventType(name, 0, 0, 0, 0, "", "")); it != types_.end()) {
      return &*it;
    }
    std::vector<std::string> strs = android::base::Split(name, ":");
    if (strs.size() != 2) {
      return nullptr;
    }
    const char* tracefs_dir = GetTraceFsDir();
    if (tracefs_dir == nullptr) {
      return nullptr;
    }
    std::string path = tracefs_dir + std::string("/events/") + strs[0] + "/" + strs[1] + "/id";
    uint64_t id;
    if (!ReadEventId(path, &id)) {
      return nullptr;
    }
    auto res = types_.emplace(name, PERF_TYPE_TRACEPOINT, id, 0, 0, "", "");
    return &*res.first;
  }

  void RemoveType(const std::string& name) { types_.erase(EventType(name, 0, 0, 0, 0, "", "")); }

  std::string ToString() {
    std::string result;
    for (auto& type : GetTypes()) {
      if (!result.empty()) {
        result.push_back('\n');
      }
      result += android::base::StrCat(type.name, " ", std::to_string(type.config));
    }
    return result;
  }

 protected:
  void LoadTypes() override {
    const char* tracefs_dir = GetTraceFsDir();
    if (tracefs_dir == nullptr) {
      return;
    }
    const std::string tracepoint_dirname = tracefs_dir + std::string("/events");
    for (const auto& system_name : GetSubDirs(tracepoint_dirname)) {
      std::string system_path = tracepoint_dirname + "/" + system_name;
      for (const auto& event_name : GetSubDirs(system_path)) {
        std::string id_path = system_path + "/" + event_name + "/id";
        uint64_t id;
        if (ReadEventId(id_path, &id)) {
          types_.emplace(system_name + ":" + event_name, PERF_TYPE_TRACEPOINT, id, 0, 0, "", "");
        }
      }
    }
  }

 private:
  bool ReadEventId(const std::string& id_path, uint64_t* id) {
    std::string id_content;
    if (!android::base::ReadFileToString(id_path, &id_content)) {
      return false;
    }
    if (!android::base::ParseUint(android::base::Trim(id_content), id)) {
      LOG(DEBUG) << "unexpected id '" << id_content << "' in " << id_path;
      return false;
    }
    return true;
  }
};

// Dynamically resolves PMU event expressions like "<pmu_name>/<term1>,<term2>/".
// Evaluates predefined event terms from events/ directory and key-value format terms.
const EventType* PMUTypeFinder::FindType(const std::string& name) {
  // If the type matches a predefined event, return it directly;
  // otherwise dynamically create an EventType for the config expression.
  if (auto type = EventTypeFinder::FindType(name)) {
    return type;
  }
  size_t slash_pos1 = name.find('/');
  size_t slash_pos2 = name.rfind('/');
  if (slash_pos1 == std::string::npos || slash_pos2 == slash_pos1 ||
      slash_pos2 != name.size() - 1) {
    return nullptr;
  }
  std::string pmu_name = name.substr(0, slash_pos1);
  std::string config_str = name.substr(slash_pos1 + 1, slash_pos2 - slash_pos1 - 1);
  auto pmu_it = pmu_type_ids_.find(pmu_name);
  if (pmu_it == pmu_type_ids_.end()) {
    return nullptr;
  }
  uint32_t type_id = pmu_it->second;
  std::filesystem::path evtdev_path = sysfs_path_ / pmu_name;
  std::vector<EventFormat> formats = ParseEventFormats(evtdev_path.string());
  EventTypeConfig event_config;
  for (const auto& s : android::base::Split(config_str, ",")) {
    std::string term = android::base::Trim(s);
    if (term.empty()) continue;
    size_t pos = term.find('=');
    std::string event_str;
    if (pos == std::string::npos) {
      std::filesystem::path event_path = evtdev_path / "events" / term;
      if (!android::base::ReadFileToString(event_path.string(), &event_str)) {
        return nullptr;
      }
    } else {
      event_str = std::move(term);
    }
    auto cfg = MakeEventConfig(event_str, formats);
    if (!cfg.has_value()) {
      return nullptr;
    }
    event_config |= *cfg;
  }
  auto res = types_.emplace(name, type_id, event_config, "", "");
  return &*res.first;
}

// Enumerates PMU devices in sysfs to populate type IDs, format templates,
// and predefined events for display in `simpleperf list`.
void PMUTypeFinder::LoadTypes() {
  for (const auto& device_name : GetSubDirs(sysfs_path_.string())) {
    std::filesystem::path evtdev_path = sysfs_path_ / device_name;
    std::filesystem::path type_path = evtdev_path / "type";
    std::string type_content;

    if (!android::base::ReadFileToString(type_path.string(), &type_content)) {
      LOG(DEBUG) << "cannot read event type: " << device_name;
      continue;
    }
    uint32_t type_id;
    if (!android::base::ParseUint(android::base::Trim(type_content), &type_id)) {
      LOG(DEBUG) << "invalid event type in: " << device_name;
      continue;
    }
    pmu_type_ids_[device_name] = type_id;

    std::vector<EventFormat> formats = ParseEventFormats(evtdev_path.string());
    for (const auto& f : formats) {
      types_.emplace(device_name + "/" + f.name + "=<value>/", type_id, 0, 0, 0, "", "");
    }

    std::filesystem::path events_dirname = evtdev_path / "events";
    for (const auto& event_name : GetEntriesInDir(events_dirname.string())) {
      std::filesystem::path event_path = events_dirname / event_name;
      std::string event_content;
      if (!android::base::ReadFileToString(event_path.string(), &event_content)) {
        LOG(DEBUG) << "cannot read event content in " << event_name;
        continue;
      }

      if (auto cfg = MakeEventConfig(event_content, formats); cfg.has_value()) {
        types_.emplace(device_name + "/" + event_name + "/", type_id, *cfg, "", "");
      } else {
        LOG(DEBUG) << "cannot handle config format in " << event_name;
      }
    }
  }
}

std::optional<EventTypeConfig> PMUTypeFinder::MakeEventConfig(
    const std::string& event_str, const std::vector<EventFormat>& formats) {
  EventTypeConfig event_config;
  for (const auto& s : android::base::Split(event_str, ",")) {
    std::string term = android::base::Trim(s);
    if (term.empty()) continue;
    size_t pos = term.find('=');
    if (pos == std::string::npos) return std::nullopt;
    std::string format = term.substr(0, pos);
    uint64_t val;
    if (!android::base::ParseUint(android::base::Trim(term.substr(pos + 1)), &val)) {
      LOG(DEBUG) << "Invalid event format value '" << term << "'";
      return std::nullopt;
    }
    bool matched = false;
    // Check if format term matches a sysfs format alias (e.g., "event=0x11" -> sysfs format/event).
    for (const auto& f : formats) {
      if (f.name == format) {
        if (f.attr == "config") {
          event_config.config |= f.MakeValue(val);
        } else if (f.attr == "config1") {
          event_config.config1 |= f.MakeValue(val);
        } else if (f.attr == "config2") {
          event_config.config2 |= f.MakeValue(val);
        } else {
          LOG(DEBUG) << "cannot support other attribute: " << term;
          return std::nullopt;
        }
        matched = true;
        break;
      }
    }
    // Fallback: If format term didn't match any sysfs format alias, check if it directly specifies
    // a raw register attribute (e.g., "config=0x11", "config1=0x22", "config2=0x33").
    if (!matched) {
      if (format == "config") {
        event_config.config |= val;
      } else if (format == "config1") {
        event_config.config1 |= val;
      } else if (format == "config2") {
        event_config.config2 |= val;
      } else {
        LOG(DEBUG) << "Unknown event format term '" << term << "'";
        return std::nullopt;
      }
    }
  }
  return event_config;
}

class ETMTypeFinder : public EventTypeFinder {
 public:
  ETMTypeFinder() : EventTypeFinder(EventFinderType::ETM) {}

 protected:
  void LoadTypes() override {
#if defined(__linux__)
    ETMRecorder::GetInstance().BuildEventTypes(types_);
#endif
  }
};

class SPETypeFinder : public EventTypeFinder {
 public:
  SPETypeFinder() : EventTypeFinder(EventFinderType::SPE) {}

  const EventType* FindType(const std::string& name) override {
    if (!IsSpeEventName(name)) {
      return nullptr;
    }
    return EventTypeFinder::FindType(name);
  }

 protected:
  void LoadTypes() override {
#if defined(__linux__)
    const std::string device_path = "/sys/bus/event_source/devices/";
    for (const auto& device_name : GetSubDirs(device_path)) {
      if (IsSpeEventName(device_name)) {
        SPERecorder& recorder = SPERecorder::GetInstance();
        std::vector<EventFormat> formats = ParseEventFormats(device_path + device_name);
        uint64_t config = 0, config1 = 0, config2 = 0, config_val = 0;
        for (const auto& f : formats) {
          if (recorder.FindSpeConfig(f.name(), &config_val)) {
            if (f.attr() == "config") {
              config |= f.MakeValue(config_val);
            } else if (f.attr() == "config1") {
              config1 |= f.MakeValue(config_val);
            } else if (f.attr() == "config2") {
              config2 |= f.MakeValue(config_val);
            }
          }
          // Build these for list command.
          std::unique_ptr<EventType> spe_event =
              BuildEventType(device_name + "/" + f.name() + "=<value>/", 0, 0, 0);
          if (spe_event != nullptr) {
            types_.emplace(std::move(*spe_event));
          }
        }
        // Build an event to be looked up later.
        std::unique_ptr<EventType> spe_event =
            BuildEventType(device_name, config, config1, config2);
        if (spe_event != nullptr) {
          types_.emplace(std::move(*spe_event));
        }
      }
    }
#endif
  }

 private:
#if defined(__linux__)
  std::unique_ptr<EventType> BuildEventType(std::string spe_device_name, uint64_t config,
                                            uint64_t config1, uint64_t config2) {
    int spe_event_type = SPERecorder::GetInstance().GetSPEEventType();
    if (spe_event_type == -1) {
      return nullptr;
    }
    if (spe_device_name.find('/') != std::string::npos) {
      return std::make_unique<EventType>(spe_device_name, spe_event_type, 0, 0, 0, "", "arm64");
    } else {
      return std::make_unique<EventType>(spe_device_name, spe_event_type, config, config1, config2,
                                         "ARM Statistical Profiling Extension", "arm64");
    }
  }
#endif
};

class RawTypeFinder : public EventTypeFinder {
 public:
  RawTypeFinder() : EventTypeFinder(EventFinderType::RAW) {}

  const EventType* AddType(EventType&& type) {
    auto result = types_.emplace(std::move(type));
    return &*(result.first);
  }

 protected:
  void LoadTypes() override {}
};

class ScopedTypeFinder : public EventTypeFinder {
 public:
  ScopedTypeFinder(std::set<EventType>&& types) : EventTypeFinder(EventFinderType::SCOPED) {
    types_ = std::move(types);
  }

 protected:
  void LoadTypes() override {}
};

EventTypeManager EventTypeManager::instance_;

EventTypeManager::EventTypeManager() {
  type_finders_.emplace_back(new BuiltinTypeFinder());
  type_finders_.emplace_back(new TracepointSystemFinder());
  type_finders_.emplace_back(new PMUTypeFinder());
  type_finders_.emplace_back(new ETMTypeFinder());
  type_finders_.emplace_back(new SPETypeFinder());
  type_finders_.emplace_back(new RawTypeFinder());
}

EventTypeManager::~EventTypeManager() {}

std::unique_ptr<EventTypeFinder>& EventTypeManager::GetFinder(EventFinderType type) {
  for (auto& finder : type_finders_) {
    if (finder->GetFinderType() == type) {
      return finder;
    }
  }
  LOG(FATAL) << "Failed to get EventTypeFinder";
  __builtin_unreachable();
}

RawTypeFinder& EventTypeManager::GetRawTypeFinder() {
  return *static_cast<RawTypeFinder*>(GetFinder(EventFinderType::RAW).get());
}

TracepointSystemFinder& EventTypeManager::GetTracepointSystemFinder() {
  return *static_cast<TracepointSystemFinder*>(GetFinder(EventFinderType::TRACEPOINT_SYSTEM).get());
}

bool EventTypeManager::ReadTracepointsFromFile(const std::string& filepath) {
  std::string data;
  if (!android::base::ReadFileToString(filepath, &data)) {
    PLOG(ERROR) << "Failed to read " << filepath;
    return false;
  }
  // Replace TracepointSystemFinder with TracepointStringFinder.
  auto& finder = GetFinder(EventFinderType::TRACEPOINT_SYSTEM);
  finder.reset(new TracepointStringFinder(std::move(data)));
  return true;
}

bool EventTypeManager::WriteTracepointsToFile(const std::string& filepath) {
  auto& tp_finder = GetTracepointSystemFinder();
  std::string s = tp_finder.ToString();
  if (!android::base::WriteStringToFile(s, filepath)) {
    PLOG(ERROR) << "Failed to store tracepoint events";
    return false;
  }
  return true;
}

bool EventTypeManager::ForEachType(const std::function<bool(const EventType&)>& callback) {
  if (scoped_finder_) {
    for (const auto& type : scoped_finder_->GetTypes()) {
      if (!callback(type)) {
        return false;
      }
    }
  } else {
    for (auto& finder : type_finders_) {
      for (const auto& type : finder->GetTypes()) {
        if (!callback(type)) {
          return false;
        }
      }
    }
  }
  return true;
}

const EventType* EventTypeManager::FindType(const std::string& name) {
  if (scoped_finder_) {
    return scoped_finder_->FindType(name);
  }
  for (auto& finder : type_finders_) {
    if (auto type = finder->FindType(name)) {
      return type;
    }
  }
  return nullptr;
}

const EventType* EventTypeManager::AddRawType(const std::string& name) {
  if (name.empty() || name[0] != 'r') {
    return nullptr;
  }
  errno = 0;
  char* end;
  uint64_t config = strtoull(&name[1], &end, 16);
  if (errno != 0 || *end != '\0') {
    return nullptr;
  }
  auto& raw_finder = GetRawTypeFinder();
  return raw_finder.AddType(EventType(name, PERF_TYPE_RAW, config, 0, 0, "", ""));
}

void EventTypeManager::RemoveProbeType(const std::string& name) {
  GetTracepointSystemFinder().RemoveType(name);
}

void EventTypeManager::SetScopedFinder(std::unique_ptr<EventTypeFinder>&& finder) {
  scoped_finder_ = std::move(finder);
}

bool EventType::SupportsExtensionRegs() const {
#if defined(__linux__) && defined(__aarch64__)
  if (!IsKernelSupportVgRegister()) {
    return false;
  }
  if (IsHardwareEvent()) {
    return true;
  }
  if (IsPmuEvent()) {
    // Look specifically for the "armv" prefix.
    // Example of PMU event name is armv8_pmuv3/bus_cycles/
    static constexpr std::string_view prefix = "armv";
    size_t pos = name.find(prefix);

    if (pos != std::string::npos) {
      uint32_t version = 0;
      const char* start = name.data() + pos + prefix.size();
      const char* end = name.data() + name.size();

      // from_chars will stops at the first non-digit (like the '_')
      auto [ptr, ec] = std::from_chars(start, end, version);

      return (ec == std::errc()) && (version >= 8);
    }
  }
#endif
  return false;
}

std::vector<int> EventType::GetPmuCpumask() const {
  std::vector<int> empty_result;
  std::string pmu;
  if (IsPmuEvent() || IsSpeEvent()) {
    pmu = name.substr(0, name.find('/'));
  } else {
    return empty_result;
  }
  std::string cpumask_path = "/sys/bus/event_source/devices/" + pmu + "/cpumask";
  std::string cpumask_content;
  if (!android::base::ReadFileToString(cpumask_path, &cpumask_content)) {
    LOG(DEBUG) << "cannot read cpumask content in " << pmu;
    return empty_result;
  }
  if (auto cpus = GetCpusFromString(cpumask_content); cpus) {
    return std::vector<int>(cpus->begin(), cpus->end());
  }
  return empty_result;
}

uint64_t EventType::GetIntelAtomCpuConfig() const {
  if (auto pos = limited_arch.find("atom="); pos != std::string::npos) {
    uint64_t atom_config;
    if (android::base::ParseUint(limited_arch.substr(pos + 5), &atom_config)) {
      return atom_config;
    }
  }
  return config;
}

bool EventType::MatchAttr(const perf_event_attr& attr) const {
  if (type != attr.type) {
    return false;
  }
  // ETM and SPE events use config registers for runtime options rather than event identification,
  // so we match them by attr.type alone.
  if (IsEtmEvent() || IsSpeEvent()) {
    return true;
  }
  return config == attr.config && config1 == attr.config1 && config2 == attr.config2;
}

std::string ScopedEventTypes::BuildString(const std::vector<const EventType*>& event_types) {
  std::string result;
  for (auto type : event_types) {
    if (!result.empty()) {
      result.push_back('\n');
    }
    result += android::base::StrCat(
        type->name, ",", std::to_string(type->type), ",", std::to_string(type->config), ",",
        std::to_string(type->config1), ",", std::to_string(type->config2));
  }
  return result;
}

ScopedEventTypes::ScopedEventTypes(const std::string& event_type_str) {
  std::set<EventType> event_types;
  for (const auto& line : android::base::Split(event_type_str, "\n")) {
    if (line.empty()) continue;

    size_t last_slash = line.rfind('/');
    size_t search_start = (last_slash != std::string::npos) ? last_slash + 1 : 0;
    size_t comma_pos = line.find(',', search_start);
    if (comma_pos == std::string::npos) continue;

    std::string name = line.substr(0, comma_pos);
    std::string type_config_str = line.substr(comma_pos + 1);
    std::vector<std::string> tokens = android::base::Split(type_config_str, ",");
    if (tokens.size() < 2) continue;

    uint32_t type = 0;
    EventTypeConfig event_config;
    if (!android::base::ParseUint(tokens[0], &type) ||
        !android::base::ParseUint(tokens[1], &event_config.config)) {
      continue;
    }
    if (tokens.size() >= 3 && !android::base::ParseUint(tokens[2], &event_config.config1)) {
      continue;
    }
    if (tokens.size() >= 4 && !android::base::ParseUint(tokens[3], &event_config.config2)) {
      continue;
    }

    event_types.emplace(name, type, event_config, "", "");
  }
  CHECK(EventTypeManager::Instance().GetScopedFinder() == nullptr);
  EventTypeManager::Instance().SetScopedFinder(
      std::make_unique<ScopedTypeFinder>(std::move(event_types)));
}

ScopedEventTypes::~ScopedEventTypes() {
  CHECK(EventTypeManager::Instance().GetScopedFinder() != nullptr);
  EventTypeManager::Instance().SetScopedFinder(nullptr);
}

const EventType* FindEventTypeByName(const std::string& name, bool report_error) {
  const EventType* event_type = EventTypeManager::Instance().FindType(name);
  if (event_type != nullptr) {
    return event_type;
  }
  event_type = EventTypeManager::Instance().AddRawType(name);
  if (event_type != nullptr) {
    return event_type;
  }
  if (report_error) {
    LOG(ERROR) << "Unknown event_type '" << name
               << "', try `simpleperf list` to list all possible event type names";
  }
  return nullptr;
}

std::unique_ptr<EventTypeAndModifier> ParseEventType(const std::string& event_type_str) {
  static std::string modifier_characters = "ukhGHp";
  std::unique_ptr<EventTypeAndModifier> event_type_modifier(new EventTypeAndModifier);
  event_type_modifier->name = event_type_str;
  std::string event_type_name = event_type_str;
  std::string modifier;
  size_t comm_pos = event_type_str.rfind(':');
  if (comm_pos != std::string::npos) {
    bool match_modifier = true;
    for (size_t i = comm_pos + 1; i < event_type_str.size(); ++i) {
      char c = event_type_str[i];
      if (c != ' ' && modifier_characters.find(c) == std::string::npos) {
        match_modifier = false;
        break;
      }
    }
    if (match_modifier) {
      event_type_name = event_type_str.substr(0, comm_pos);
      modifier = event_type_str.substr(comm_pos + 1);
    }
  }
  const EventType* event_type = FindEventTypeByName(event_type_name);
  if (event_type == nullptr) {
    // Try if the modifier belongs to the event type name, like some tracepoint events.
    if (!modifier.empty()) {
      event_type_name = event_type_str;
      modifier.clear();
      event_type = FindEventTypeByName(event_type_name);
    }
    if (event_type == nullptr) {
      return nullptr;
    }
  }
  event_type_modifier->event_type = *event_type;
  if (modifier.find_first_of("ukh") != std::string::npos) {
    event_type_modifier->exclude_user = true;
    event_type_modifier->exclude_kernel = true;
    event_type_modifier->exclude_hv = true;
  }
  if (modifier.find_first_of("GH") != std::string::npos) {
    event_type_modifier->exclude_guest = true;
    event_type_modifier->exclude_host = true;
  }

  for (auto& c : modifier) {
    switch (c) {
      case 'u':
        event_type_modifier->exclude_user = false;
        break;
      case 'k':
        event_type_modifier->exclude_kernel = false;
        break;
      case 'h':
        event_type_modifier->exclude_hv = false;
        break;
      case 'G':
        event_type_modifier->exclude_guest = false;
        break;
      case 'H':
        event_type_modifier->exclude_host = false;
        break;
      case 'p':
        event_type_modifier->precise_ip++;
        break;
      case ' ':
        break;
      default:
        LOG(ERROR) << "Unknown event type modifier '" << c << "'";
    }
  }
  event_type_modifier->modifier = modifier;
  return event_type_modifier;
}

bool IsSpeEventType(const perf_event_attr& attr) {
  std::string event_name = GetEventNameByAttr(attr);
  return IsSpeEventName(event_name);
}

}  // namespace simpleperf
