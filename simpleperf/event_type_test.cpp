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

  std::filesystem::path events_dir = pmu_dir / "events";
  ASSERT_TRUE(std::filesystem::create_directory(events_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("event=0x42\n", (events_dir / "my_event").string()));

  PMUTypeFinder finder(tmpdir.path);
  const EventType* type = finder.FindType("test_pmu/my_event/");
  ASSERT_TRUE(type != nullptr);
  ASSERT_EQ(type->type, 20u);
  ASSERT_EQ(type->config, 0x42u);
}
