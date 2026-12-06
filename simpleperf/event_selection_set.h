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

#ifndef SIMPLE_PERF_EVENT_SELECTION_SET_H_
#define SIMPLE_PERF_EVENT_SELECTION_SET_H_

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <vector>

#include <android-base/macros.h>

#include "AddrFilter.h"
#include "ETMRecorder.h"
#include "IOEventLoop.h"
#include "RecordReadThread.h"
#include "event_attr.h"
#include "event_fd.h"
#include "event_type.h"
#include "perf_event.h"
#include "record.h"

namespace simpleperf {

constexpr double DEFAULT_PERIOD_TO_CHECK_MONITORED_TARGETS_IN_SEC = 1;
constexpr uint64_t DEFAULT_SAMPLE_FREQ_FOR_NONTRACEPOINT_EVENT = 4000;
constexpr uint64_t DEFAULT_SAMPLE_PERIOD_FOR_TRACEPOINT_EVENT = 1;

struct CounterInfo {
  pid_t tid;
  int cpu;
  PerfCounter counter;
};

struct CountersInfo {
  uint32_t group_id;
  std::string event_name;
  std::string event_modifier;
  std::vector<CounterInfo> counters;
};

struct SampleRate {
  // There are two ways to set sample rate:
  // 1. sample_freq: take [sample_freq] samples every second.
  // 2. sample_period: take one sample every [sample_period] events happen.
  uint64_t sample_freq;
  uint64_t sample_period;
  SampleRate(uint64_t freq = 0, uint64_t period = 0) : sample_freq(freq), sample_period(period) {}
  bool UseFreq() const {
    // Only use one way to set sample rate.
    CHECK_NE(sample_freq != 0u, sample_period != 0u);
    return sample_freq != 0u;
  }
};

// EventSelectionSet helps to monitor events. It is used in following steps:
// 1. Create an EventSelectionSet, and add event types to monitor by calling
//    AddEventType() or AddEventGroup().
// 2. Define how to monitor events by calling SetEnableOnExec(), SampleIdAll(),
//    SetSampleFreq(), etc.
// 3. Start monitoring by calling OpenEventFilesForCpus() or
//    OpenEventFilesForThreadsOnCpus(). If SetEnableOnExec() has been called
//    in step 2, monitor will be delayed until the monitored thread calls
//    exec().
// 4. Read counters by calling ReadCounters(), or read mapped event records
//    by calling MmapEventFiles(), PrepareToReadMmapEventData() and
//    FinishReadMmapEventData().
// 5. Stop monitoring automatically in the destructor of EventSelectionSet by
//    closing perf event files.

class EventSelectionSet {
 public:
  EventSelectionSet(bool for_stat_cmd);
  ~EventSelectionSet();

  bool empty() const { return groups_.empty(); }

  bool AddEventType(const std::string& event_name, bool check = true);
  bool AddEventType(const std::string& event_name, const SampleRate& sample_rate);
  bool AddEventGroup(const std::vector<std::string>& event_names, bool check = true);
  // For each sample generated for the existing event group, add counters for selected events.
  bool AddCounters(const std::vector<std::string>& event_names);
  std::vector<const EventType*> GetEvents() const;
  std::vector<const EventType*> GetTracepointEvents() const;
  bool ExcludeKernel() const;
  bool HasAuxTrace() const { return (has_aux_trace_etm_ || has_aux_trace_spe_); }
  bool HasAuxTraceEtm() const { return has_aux_trace_etm_; }
  bool HasAuxTraceSpe() const { return has_aux_trace_spe_; }
  bool HasSampleEvent() const { return has_sample_event_; }
  EventAttrIds GetEventAttrWithId() const;
  std::unordered_map<uint64_t, std::string> GetEventNamesById() const;
  std::unordered_map<uint64_t, int> GetCpusById() const;
  std::map<int, size_t> GetHardwareCountersForCpus() const;

  void SetEnableCondition(bool enable_on_open, bool enable_on_exec);
  bool IsEnabledOnExec() const;
  void SampleIdAll();
  // Only set sample rate for events that haven't set sample rate.
  void SetSampleRateForNewEvents(const SampleRate& rate);
  // Set on which cpus to monitor events. Only set cpus for events that haven't set before.
  void SetCpusForNewEvents(const std::vector<int>& cpus);
  bool SetBranchSampling(uint64_t branch_sample_type);
  void EnableFpCallChainSampling();
  bool EnableDwarfCallChainSampling(uint32_t dump_stack_size);
  void SetInherit(bool enable);
  void EnablePerfFormatGroup();
  void SetClockId(int clock_id);
  bool NeedKernelSymbol() const;
  void SetRecordNotExecutableMaps(bool record);
  bool RecordNotExecutableMaps() const;
  void EnableSwitchRecord();
  void WakeupPerSample();
  void SetAddrFilters(std::vector<AddrFilter>&& filters) { addr_filters_ = std::move(filters); }
  void SetEtmOptions(const ETMRecordingOptions& options) { etm_options_ = options; }
  bool SetTracepointFilter(const std::string& filter);

  template <typename Collection = std::vector<pid_t>>
  void AddMonitoredProcesses(const Collection& processes) {
    processes_.insert(processes.begin(), processes.end());
  }

  template <typename Collection = std::vector<pid_t>>
  void AddMonitoredThreads(const Collection& threads) {
    threads_.insert(threads.begin(), threads.end());
  }

  const std::set<pid_t>& GetMonitoredProcesses() const { return processes_; }

  const std::set<pid_t>& GetMonitoredThreads() const { return threads_; }

  void ClearMonitoredTargets() {
    processes_.clear();
    threads_.clear();
  }

  bool HasMonitoredTarget() const { return !processes_.empty() || !threads_.empty(); }

  IOEventLoop* GetIOEventLoop() { return loop_.get(); }

  bool OpenEventFiles();
  bool OpenEventFilesForThreads(const std::set<pid_t>& threads);
  bool ReadCounters(std::vector<CountersInfo>& counters);
  bool MmapEventFiles(size_t min_mmap_pages, size_t max_mmap_pages, size_t aux_buffer_size,
                      size_t record_buffer_size, bool allow_truncating_samples, bool exclude_perf,
                      std::chrono::milliseconds etm_flush_interval = 100ms);
  bool PrepareToReadMmapEventData(const std::function<bool(Record*)>& callback);
  bool SyncKernelBuffer();
  bool FinishReadMmapEventData();
  bool StopKernelBufferUpdate();
  void CloseEventFiles();

  // Functions for stat command:
  // Configure the first event to only record COMM (thread name) records.
  void SetRecordingThreadNamesForStatCmd();
  // Dynamically add new threads to the mmap event data polling (RecordReadPoll).
  bool AddThreadsToMmapEventData(const std::set<pid_t>& threads);
  // Set up interval event for stat command.
  bool SetIntervalEventForStatCmd(const std::string& interval_event_name,
                                  const SampleRate& sample_rate);
  // Get map from event id to event type and modifier.
  std::unordered_map<uint64_t, EventTypeAndModifier> GetEventTypeAndModifiersById() const;

  const simpleperf::RecordStat& GetRecordStat() { return record_read_helper_->GetStat(); }

  // Stop profiling if all monitored processes/threads don't exist.
  bool StopWhenNoMoreTargets(
      double check_interval_in_sec = DEFAULT_PERIOD_TO_CHECK_MONITORED_TARGETS_IN_SEC);

  bool SetEnableEvents(bool enable);
  bool EnableETMEvents();
  bool DisableETMEvents();

  std::optional<TimeConvRecord> CreateTimeConvRecord();

 private:
  struct EventSelection {
    EventTypeAndModifier event_type_modifier;
    perf_event_attr event_attr;
    std::vector<std::unique_ptr<EventFd>> event_fds;
    // counters for event files closed for cpu hotplug events
    std::vector<CounterInfo> hotplugged_counters;
    std::vector<int> allowed_cpus;
    std::string tracepoint_filter;
  };

  struct EventSelectionGroup {
    std::vector<EventSelection> selections;
    bool set_sample_rate = false;
    // Select on which cpus to monitor this event group:
    // If cpus = {}, monitor on all cpus, with a perf event file for each cpu. This is the default
    // option.
    // If cpus = {-1}, monitor on all cpus, with a perf event file shared by all cpus.
    // Otherwise, monitor on selected cpus, with a perf event file for each cpu.
    std::vector<int> cpus;
  };

  bool BuildAndCheckEventSelection(const std::string& event_name, bool first_event,
                                   EventSelection* selection, bool check);
  void UnionSampleType();
  void SetSampleRateForGroup(EventSelectionGroup& group, const SampleRate& rate);
  bool OpenEventFilesOnGroup(EventSelectionGroup& group, pid_t tid, int cpu,
                             std::string* failed_event_type);
  bool ApplyFilters();
  bool ApplyAddrFilters();
  bool ApplyTracepointFilters();
  bool ReadMmapEventData(bool with_time_limit);

  bool CheckMonitoredTargets();
  bool HasSampler();
  void InitializeCountersMetadata(std::vector<CountersInfo>& counters);
  bool ReadGroupCounters(const EventSelectionGroup& group, size_t group_leader_index,
                         std::vector<CountersInfo>& counters);
  bool ReadNonGroupCounters(const EventSelectionGroup& group, size_t group_leader_index,
                            std::vector<CountersInfo>& counters);
  void TraceCounters(const std::vector<CountersInfo>& counters);

  EventSelection& GetFirstEventSelection();

  const bool for_stat_cmd_;

  std::vector<EventSelectionGroup> groups_;
  std::set<pid_t> processes_;
  std::set<pid_t> threads_;

  std::unique_ptr<IOEventLoop> loop_;
  std::function<bool(Record*)> record_callback_;

  std::unique_ptr<simpleperf::RecordReadHelper> record_read_helper_;

  bool has_aux_trace_etm_ = false;
  bool has_aux_trace_spe_ = false;
  bool has_sample_event_ = false;
  std::optional<bool> atrace_enabled_;
  std::vector<AddrFilter> addr_filters_;
  ETMRecordingOptions etm_options_;
  std::optional<SampleRate> sample_rate_;
  std::optional<std::vector<int>> cpus_;

  std::set<int> etm_event_cpus_;
  std::set<int>::const_iterator etm_event_cpus_it_;

  DISALLOW_COPY_AND_ASSIGN(EventSelectionSet);
};

bool IsBranchSamplingSupported();
bool IsDwarfCallChainSamplingSupported();
bool IsDumpingRegsForTracepointEventsSupported();
bool IsSettingClockIdSupported();
bool IsMmap2Supported();
bool IsHardwareEventSupported();
bool IsSwitchRecordSupported();
bool IsKernelEventSupported();
bool IsKernelSupportVgRegister();
bool IsSampleReadSupportedWithThreadInherit();

}  // namespace simpleperf

#endif  // SIMPLE_PERF_EVENT_SELECTION_SET_H_
