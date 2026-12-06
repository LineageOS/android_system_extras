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

#include <benchmark/benchmark.h>
#include <unistd.h>
#include <string>
#include <vector>

#include "event_selection_set.h"
#include "test_util.h"

using namespace simpleperf;

static void BM_GroupRead(benchmark::State& state) {
  if (!HasHardwareCounter()) {
    state.SkipWithError("No hardware counters");
    return;
  }
  std::vector<std::string> events = {"cpu-cycles", "instructions", "cache-references",
                                     "cache-misses"};
  EventSelectionSet group_ess(true);
  if (!group_ess.AddEventGroup(events)) {
    state.SkipWithError("Failed to add event group");
    return;
  }
  group_ess.AddMonitoredProcesses({getpid()});
  group_ess.EnablePerfFormatGroup();
  if (!group_ess.OpenEventFiles()) {
    state.SkipWithError("Failed to open event files");
    return;
  }
  std::vector<CountersInfo> group_counters;
  if (!group_ess.ReadCounters(group_counters)) {
    state.SkipWithError("Failed to read counters");
    return;
  }

  for (auto _ : state) {
    benchmark::DoNotOptimize(group_ess.ReadCounters(group_counters));
  }
}
BENCHMARK(BM_GroupRead);

static void BM_NonGroupRead(benchmark::State& state) {
  if (!HasHardwareCounter()) {
    state.SkipWithError("No hardware counters");
    return;
  }
  std::vector<std::string> events = {"cpu-cycles", "instructions", "cache-references",
                                     "cache-misses"};
  EventSelectionSet non_group_ess(false);
  for (const auto& event : events) {
    if (!non_group_ess.AddEventType(event)) {
      state.SkipWithError("Failed to add event type");
      return;
    }
  }
  non_group_ess.AddMonitoredProcesses({getpid()});
  if (!non_group_ess.OpenEventFiles()) {
    state.SkipWithError("Failed to open event files");
    return;
  }
  std::vector<CountersInfo> non_group_counters;
  if (!non_group_ess.ReadCounters(non_group_counters)) {
    state.SkipWithError("Failed to read counters");
    return;
  }

  for (auto _ : state) {
    benchmark::DoNotOptimize(non_group_ess.ReadCounters(non_group_counters));
  }
}
BENCHMARK(BM_NonGroupRead);

BENCHMARK_MAIN();
