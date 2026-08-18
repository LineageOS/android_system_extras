/*
 * Copyright (C) 2025 The Android Open Source Project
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

#include <gtest/gtest.h>

#include <android-base/file.h>
#include <format>

#include "ETMConstants.h"
#include "ETMRecorder.h"

#include "environment.h"

using namespace simpleperf;

static void CreateMockEtmDir(const std::filesystem::path& pmu_dir, bool has_trbe, bool has_etr) {
  ASSERT_TRUE(std::filesystem::create_directories(pmu_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("10\n", (pmu_dir / "type").string()));

  std::filesystem::path format_dir = pmu_dir / "format";
  ASSERT_TRUE(std::filesystem::create_directories(format_dir));
  ASSERT_TRUE(android::base::WriteStringToFile("config:1\n", (format_dir / "contextid").string()));
  ASSERT_TRUE(
      android::base::WriteStringToFile("config3:0-11\n", (format_dir / "cc_threshold").string()));

  std::filesystem::path sinks_dir = pmu_dir / "sinks";
  ASSERT_TRUE(std::filesystem::create_directories(sinks_dir));
  if (has_etr) {
    ASSERT_TRUE(android::base::WriteStringToFile("0x1\n", (sinks_dir / "tmc_etr0").string()));
    ASSERT_TRUE(android::base::WriteStringToFile("0x2\n", (sinks_dir / "tmc_etr1").string()));
  }

  uint32_t trcidr0 = (1U << 24) | (1U << 7) | (1U << 9);  // TS, CYCACC, RETSTK supported
  for (int cpu : GetOnlineCpus()) {
    std::filesystem::path cpu_dir = pmu_dir / std::format("cpu{}", cpu);
    if (has_trbe) {
      ASSERT_TRUE(android::base::WriteStringToFile(
          std::to_string(cpu) + "\n", (sinks_dir / std::format("trbe{}", cpu)).string()));
    }
    ASSERT_TRUE(std::filesystem::create_directories(cpu_dir / "trcidr"));
    ASSERT_TRUE(std::filesystem::create_directories(cpu_dir / "mgmt"));

    ASSERT_TRUE(android::base::WriteStringToFile(std::format("0x{:x}\n", trcidr0),
                                                 (cpu_dir / "trcidr/trcidr0").string()));
    ASSERT_TRUE(android::base::WriteStringToFile("0x400\n",
                                                 (cpu_dir / "trcidr/trcidr1").string()));  // v4.0
    ASSERT_TRUE(android::base::WriteStringToFile(
        "0x80\n", (cpu_dir / "trcidr/trcidr2").string()));  // ContextID
    ASSERT_TRUE(android::base::WriteStringToFile("0x0\n", (cpu_dir / "trcidr/trcidr4").string()));
    ASSERT_TRUE(android::base::WriteStringToFile("0x0\n", (cpu_dir / "trcidr/trcidr8").string()));
    ASSERT_TRUE(
        android::base::WriteStringToFile("0xc\n", (cpu_dir / "mgmt/trcauthstatus").string()));
  }
}

// @CddTest = 6.1/C-0-2
TEST(ETMRecorder, get_etm_event_name_with_configs) {
  TemporaryDir tmpdir;
  std::filesystem::path pmu_dir = std::filesystem::path(tmpdir.path) / "cs_etm";
  CreateMockEtmDir(pmu_dir, /*has_trbe=*/true, /*has_etr=*/true);

  auto recorder = ETMRecorder::CreateInstanceForTesting(pmu_dir);
  auto res1 = recorder->CheckEtmSupport();
  ASSERT_TRUE(res1.has_value()) << res1.error();
  ASSERT_TRUE(recorder->HasCcThresholdSupport());

  // 1. Default options with TRBE sink present.
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm", {}), "cs-etm/contextid=1/");

  // 2. Explicit ETR sinks.
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm/@tmc_etr0/", {}),
            "cs-etm/contextid=1,sinkid=0x1/");
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm/@tmc_etr1/", {}),
            "cs-etm/contextid=1,sinkid=0x2/");

  // 3. Custom options: timestamp, cycles, retstack, threshold.
  ETMRecordingOptions options;
  options.record_timestamp = true;
  options.timestamp_interval = 4;
  options.record_cycles = true;
  options.cycle_threshold = 100;
  options.use_retstack = true;

  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm", options),
            "cs-etm/cc_threshold=100,contextid=1,cycacc=1,retstack=1,timestamp=4/");
  // 4. Modifiers like :u, :k, or sink with modifier.
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm:u", options),
            "cs-etm/cc_threshold=100,contextid=1,cycacc=1,retstack=1,timestamp=4/u");
  ASSERT_FALSE(recorder->GetEtmEventNameWithConfigs("cs-etm/@invalid_sink/", options).has_value());

  // 5. Pre-existing custom options in / / combined with -- options.
  // Custom timestamp=2 overrides default timestamp interval=4 while merging cc_threshold,
  // contextid, cycacc, retstack.
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm/timestamp=2/", options),
            "cs-etm/cc_threshold=100,contextid=1,cycacc=1,retstack=1,timestamp=2/");

  // Custom contextid2=1 and timestamp=8 combined with modifier /u.
  ASSERT_EQ(recorder->GetEtmEventNameWithConfigs("cs-etm/contextid2=1,timestamp=8/u", options),
            "cs-etm/cc_threshold=100,contextid2=1,cycacc=1,retstack=1,timestamp=8/u");

  // Verify etm_config_reg_ bitmask matches the merged options.
  auto etm_event_name =
      recorder->GetEtmEventNameWithConfigs("cs-etm/contextid2=1,timestamp=8/u", options);
  ASSERT_TRUE(etm_event_name.has_value());
  ScopedEventTypes scoped_types(
      "cs-etm/cc_threshold=100,contextid2=1,cycacc=1,retstack=1,timestamp=8/,10,0,0,0,0");
  auto event_type = ParseEventType(etm_event_name.value());
  ASSERT_TRUE(event_type != nullptr);
  auto aux_record = recorder->CreateAuxTraceInfoRecord(event_type->event_type);
  auto ete_info = reinterpret_cast<const AuxTraceInfoRecord::ETEInfo<1>*>(aux_record.data->info);
  uint64_t expected_reg = (1U << ETM4_CFG_BIT_VMID) | (1U << ETM4_CFG_BIT_VMID_OPT) |
                          (1U << ETM4_CFG_BIT_TS) | (1U << ETM4_CFG_BIT_CYCACC) |
                          (1U << ETM4_CFG_BIT_RETSTK);
  ASSERT_EQ(ete_info[0].trcconfigr, expected_reg);
}
