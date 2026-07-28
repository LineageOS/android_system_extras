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

#include <android-base/file.h>
#include <gtest/gtest.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <filesystem>

#include "event_attr.h"
#include "event_type.h"
#include "event_type_impl.h"

using namespace simpleperf;

TEST(event_type, pmu_type_finder) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "test_pmu";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("20\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:0-15\n", (format_dir / "event").string()));
  ASSERT_TRUE(android::base::WriteStringToFile("config1:0-15\n", (format_dir / "filter").string()));
  ASSERT_TRUE(android::base::WriteStringToFile("config2:0-15\n", (format_dir / "opt").string()));

  std::filesystem::path events_dir = pmu_dir / "events";
  ASSERT_TRUE(std::filesystem::create_directory(events_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("event=0x42,filter=0x12,opt=0x34\n",
                                               (events_dir / "my_event").string()));

  PMUTypeFinder finder(tmpdir.path);
  const EventType* type = finder.FindType("test_pmu/my_event/");
  ASSERT_TRUE(type != nullptr);
  ASSERT_EQ(type->type, 20u);
  ASSERT_EQ(type->config, 0x42u);
  ASSERT_EQ(type->config1, 0x12u);
  ASSERT_EQ(type->config2, 0x34u);
}

TEST(event_type, pmu_type_finder_dynamic) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "test_pmu";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("20\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:0-15\n", (format_dir / "event").string()));
  ASSERT_TRUE(android::base::WriteStringToFile("config1:0-15\n", (format_dir / "filter").string()));
  ASSERT_TRUE(android::base::WriteStringToFile("config2:0-15\n", (format_dir / "opt").string()));

  std::filesystem::path events_dir = pmu_dir / "events";
  ASSERT_TRUE(std::filesystem::create_directory(events_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("event=0x11\n", (events_dir / "my_event").string()));

  PMUTypeFinder finder(tmpdir.path);

  const EventType* type1 = finder.FindType("test_pmu/my_event,filter=0x22,opt=0x33/");
  ASSERT_NE(type1, nullptr);
  ASSERT_EQ(type1->type, 20u);
  ASSERT_EQ(type1->config, 0x11u);
  ASSERT_EQ(type1->config1, 0x22u);
  ASSERT_EQ(type1->config2, 0x33u);

  const EventType* type2 = finder.FindType("test_pmu/event=0x55,filter=0x66,opt=0x77/");
  ASSERT_NE(type2, nullptr);
  ASSERT_EQ(type2->type, 20u);
  ASSERT_EQ(type2->config, 0x55u);
  ASSERT_EQ(type2->config1, 0x66u);
  ASSERT_EQ(type2->config2, 0x77u);
}

TEST(event_type, parse_event_formats_range) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "test_pmu";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("20\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:0-7\n", (format_dir / "event").string()));
  ASSERT_TRUE(
      android::base::WriteStringToFile("config1:12-15\n", (format_dir / "filter").string()));

  PMUTypeFinder finder(tmpdir.path);

  const EventType* type = finder.FindType("test_pmu/event=0xff,filter=0xf/");
  ASSERT_NE(type, nullptr);
  ASSERT_EQ(type->config, 0xffu);
  ASSERT_EQ(type->config1, 0xf000u);
}

TEST(event_type, config3_and_config4_propagation) {
  EventType type("test_event", 1, 10, 20, 30, 40, 50, "desc", "arch");
  ASSERT_EQ(type.config3, 40u);
  ASSERT_EQ(type.config4, 50u);

  perf_event_attr attr = CreateDefaultPerfEventAttr(type);
  ASSERT_EQ(attr.config3, 40u);
  ASSERT_EQ(attr.config4, 50u);

  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "test_pmu";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("20\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config3:0-15\n", (format_dir / "field3").string()));
  ASSERT_TRUE(
      android::base::WriteStringToFile("config4:16-31\n", (format_dir / "field4").string()));

  PMUTypeFinder finder(tmpdir.path);

  const EventType* parsed = finder.FindType("test_pmu/field3=0x1234,field4=0x5678/");
  ASSERT_NE(parsed, nullptr);
  ASSERT_EQ(parsed->config3, 0x1234u);
  ASSERT_EQ(parsed->config4, 0x56780000u);
}

TEST(event_type, scoped_event_types_and_get_event_name_by_attr) {
  {
    EventType type1("pmu1/event1/", 20, 0x10, 0x20, 0x30, 0x40, 0x50, "", "");
    EventType type2("pmu1/event2/", 20, 0x10, 0x20, 0x30, 0x40, 0x60, "", "");
    EventType type3("pmu1/event=1,filter=2/", 20, 0x10, 0x20, 0x50, 0x70, 0x80, "", "");
    std::string serialized = ScopedEventTypes::BuildString({&type1, &type2, &type3});

    ScopedEventTypes scoped(serialized);
    const EventType* found1 = EventTypeManager::Instance().FindType("pmu1/event1/");
    ASSERT_NE(found1, nullptr);
    ASSERT_EQ(found1->config1, 0x20u);
    ASSERT_EQ(found1->config2, 0x30u);
    ASSERT_EQ(found1->config3, 0x40u);
    ASSERT_EQ(found1->config4, 0x50u);

    const EventType* found2 = EventTypeManager::Instance().FindType("pmu1/event2/");
    ASSERT_NE(found2, nullptr);
    ASSERT_EQ(found2->config1, 0x20u);
    ASSERT_EQ(found2->config2, 0x30u);
    ASSERT_EQ(found2->config3, 0x40u);
    ASSERT_EQ(found2->config4, 0x60u);

    const EventType* found3 = EventTypeManager::Instance().FindType("pmu1/event=1,filter=2/");
    ASSERT_NE(found3, nullptr);
    ASSERT_EQ(found3->type, 20u);
    ASSERT_EQ(found3->config, 0x10u);
    ASSERT_EQ(found3->config1, 0x20u);
    ASSERT_EQ(found3->config2, 0x50u);
    ASSERT_EQ(found3->config3, 0x70u);
    ASSERT_EQ(found3->config4, 0x80u);

    perf_event_attr attr1 = CreateDefaultPerfEventAttr(*found1);
    perf_event_attr attr2 = CreateDefaultPerfEventAttr(*found2);
    ASSERT_EQ(GetEventNameByAttr(attr1), "pmu1/event1/");
    ASSERT_EQ(GetEventNameByAttr(attr2), "pmu1/event2/");

    perf_event_attr attr1_mod = attr1;
    attr1_mod.exclude_kernel = 1;
    attr1_mod.exclude_hv = 1;
    perf_event_attr attr2_mod = attr2;
    attr2_mod.exclude_user = 1;
    attr2_mod.exclude_hv = 1;
    attr2_mod.precise_ip = 2;
    ASSERT_EQ(GetEventNameByAttr(attr1_mod), "pmu1/event1/u");
    ASSERT_EQ(GetEventNameByAttr(attr2_mod), "pmu1/event2/kpp");
  }

  {
    // Test legacy perf.data format with 2 numeric fields (type, config)
    ScopedEventTypes legacy_scoped("cpu-cycles,0,100\npmu1/event=1,filter=2/,20,200");
    const EventType* legacy_found1 = EventTypeManager::Instance().FindType("cpu-cycles");
    ASSERT_NE(legacy_found1, nullptr);
    ASSERT_EQ(legacy_found1->type, 0u);
    ASSERT_EQ(legacy_found1->config, 100u);
    ASSERT_EQ(legacy_found1->config1, 0u);
    ASSERT_EQ(legacy_found1->config2, 0u);

    const EventType* legacy_found2 =
        EventTypeManager::Instance().FindType("pmu1/event=1,filter=2/");
    ASSERT_NE(legacy_found2, nullptr);
    ASSERT_EQ(legacy_found2->type, 20u);
    ASSERT_EQ(legacy_found2->config, 200u);
    ASSERT_EQ(legacy_found2->config1, 0u);
    ASSERT_EQ(legacy_found2->config2, 0u);
  }

  {
    EventType type4("cpu-cycles", 0, 0, 0, 0, 0, 0, "", "");
    std::string serialized2 = ScopedEventTypes::BuildString({&type4});
    ScopedEventTypes scoped2(serialized2);
    const EventType* found4 = EventTypeManager::Instance().FindType("cpu-cycles");
    ASSERT_NE(found4, nullptr);
    perf_event_attr attr4 = CreateDefaultPerfEventAttr(*found4);
    attr4.exclude_kernel = 1;
    attr4.exclude_hv = 1;
    ASSERT_EQ(GetEventNameByAttr(attr4), "cpu-cycles:u");
  }
}

TEST(event_type, extract_modifier) {
  // Non-PMU colon modifier syntax
  auto [name1, mod1] = ExtractModifier("cpu-cycles:u");
  ASSERT_EQ(name1, "cpu-cycles");
  ASSERT_EQ(mod1, "u");

  // PMU trailing slash modifier syntax
  auto [name2, mod2] = ExtractModifier("test_pmu/cpu_cycles/u");
  ASSERT_EQ(name2, "test_pmu/cpu_cycles/");
  ASSERT_EQ(mod2, "u");

  // Multi-character modifier
  auto [name3, mod3] = ExtractModifier("test_pmu/cpu_cycles/uk");
  ASSERT_EQ(name3, "test_pmu/cpu_cycles/");
  ASSERT_EQ(mod3, "uk");

  // No modifier
  auto [name4, mod4] = ExtractModifier("cpu-cycles");
  ASSERT_EQ(name4, "cpu-cycles");
  ASSERT_TRUE(mod4.empty());

  // PMU event without modifier ending with slash
  auto [name5, mod5] = ExtractModifier("test_pmu/cpu_cycles/");
  ASSERT_EQ(name5, "test_pmu/cpu_cycles/");
  ASSERT_TRUE(mod5.empty());
}

TEST(event_type, parse_event_type_with_modifiers) {
  auto event = ParseEventType("cpu-cycles:u");
  ASSERT_NE(event, nullptr);
  ASSERT_FALSE(event->exclude_user);
  ASSERT_TRUE(event->exclude_kernel);

  ScopedEventTypes scoped_types("test_pmu/cpu_cycles/,20,0x11,0,0,0,0");
  auto pmu_event = ParseEventType("test_pmu/cpu_cycles/u");
  ASSERT_NE(pmu_event, nullptr);
  ASSERT_EQ(pmu_event->name, "test_pmu/cpu_cycles/u");
  ASSERT_EQ(pmu_event->event_type.name, "test_pmu/cpu_cycles/");
  ASSERT_FALSE(pmu_event->exclude_user);
  ASSERT_TRUE(pmu_event->exclude_kernel);
}

TEST(event_type, spe_pmu_type_finder) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "arm_spe_0";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("12\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:0\n", (format_dir / "ts_enable").string()));
  ASSERT_TRUE(
      android::base::WriteStringToFile("config:1-2\n", (format_dir / "load_filter").string()));

  PMUTypeFinder finder(tmpdir.path);
  const EventType* type1 = finder.FindType("arm_spe_0/ts_enable=1,load_filter=2/");
  ASSERT_NE(type1, nullptr);
  ASSERT_EQ(type1->type, 12u);
  ASSERT_EQ(type1->config, 0x5u);  // ts_enable (bit 0 = 1) | load_filter (bits 1-2 = 4)

  const EventType* type2 = finder.FindType("arm_spe/ts_enable=1,load_filter=2/");
  ASSERT_NE(type2, nullptr);
  ASSERT_EQ(type2->type, 12u);
  ASSERT_EQ(type2->config, 0x5u);

  const EventType* type3 = finder.FindType("arm_spe");
  ASSERT_NE(type3, nullptr);
  ASSERT_EQ(type3->type, 12u);

  const EventType* type4 = finder.FindType("arm_spe_0");
  ASSERT_NE(type4, nullptr);
  ASSERT_EQ(type4->type, 12u);
}

TEST(event_type, etm_pmu_type_finder) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "cs_etm";
  ASSERT_TRUE(std::filesystem::create_directory(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("10\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directory(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:0\n", (format_dir / "cycacc").string()));
  ASSERT_TRUE(android::base::WriteStringToFile("config:1-2\n", (format_dir / "sinkid").string()));

  std::filesystem::path sinks_dir = pmu_dir / "sinks";
  ASSERT_TRUE(std::filesystem::create_directory(sinks_dir));
  ASSERT_TRUE(std::filesystem::create_directory(sinks_dir / "tmc_etr0"));

  PMUTypeFinder finder(tmpdir.path);
  const EventType* type1 = finder.FindType("cs_etm/cycacc=1,sinkid=2/");
  ASSERT_NE(type1, nullptr);
  ASSERT_EQ(type1->type, 10u);
  ASSERT_EQ(type1->config, 0x5u);

  const EventType* type2 = finder.FindType("cs-etm/cycacc=1,sinkid=2/");
  ASSERT_NE(type2, nullptr);
  ASSERT_EQ(type2->type, 10u);
  ASSERT_EQ(type2->config, 0x5u);

  const EventType* type3 = finder.FindType("cs-etm");
  ASSERT_NE(type3, nullptr);
  ASSERT_EQ(type3->type, 10u);

  const EventType* type4 = finder.FindType("cs_etm");
  ASSERT_NE(type4, nullptr);
  ASSERT_EQ(type4->type, 10u);

  const EventType* type5 = finder.FindType("cs-etm/@tmc_etr0/");
  ASSERT_NE(type5, nullptr);
  ASSERT_EQ(type5->type, 10u);
}
