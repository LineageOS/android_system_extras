/*
 * Copyright (C) 2016 The Android Open Source Project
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

#include <memory>
#include <optional>
#include <queue>
#include <utility>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/strings.h>

#include "ETMDecoder.h"
#include "JITDebugReader.h"
#include "RecordFilter.h"
#include "SPEDecoder.h"
#include "dso.h"
#include "event_attr.h"
#include "event_type.h"
#include "record_file.h"
#include "report_utils.h"
#include "thread_tree.h"
#include "tracing.h"
#include "utils/system_utils.h"

#include "include/simpleperf_export.h"

extern "C" {

struct Sample {
  uint64_t ip;
  uint32_t pid;
  uint32_t tid;
  const char* thread_comm;
  uint64_t time;
  uint32_t in_kernel;
  uint32_t cpu;
  uint64_t period;
};

struct TracingFieldFormat {
  const char* name;
  uint32_t offset;
  uint32_t elem_size;
  uint32_t elem_count;
  uint32_t is_signed;
  uint32_t is_dynamic;
};

struct TracingDataFormat {
  uint32_t size;
  uint32_t field_count;
  TracingFieldFormat* fields;
};

struct Event {
  const char* name;
  TracingDataFormat tracing_data_format;
};

struct Mapping {
  uint64_t start;
  uint64_t end;
  uint64_t pgoff;
};

struct SymbolEntry {
  const char* dso_name;
  uint64_t vaddr_in_file;
  const char* symbol_name;
  uint64_t symbol_addr;
  uint64_t symbol_len;
  Mapping* mapping;
};

struct CallChainEntry {
  uint64_t ip;
  SymbolEntry symbol;
};

struct CallChain {
  uint32_t nr;
  CallChainEntry* entries;
};

struct EventCounter {
  const char* name;
  uint64_t id;
  uint64_t count;
};

struct EventCountersView {
  size_t nr;
  EventCounter* event_counter;
};

struct FeatureSection {
  const char* data;
  uint32_t data_size;
};

struct BuildIdPair {
  const unsigned char* build_id;
  const char* filename;
};

struct DsoAddress {
  const char* path;
  uint64_t offset;
};

struct Thread {
  int pid;
  int tid;
  const char* comm;
};

}  // extern "C"

namespace simpleperf {
namespace {

struct EventInfo {
  perf_event_attr attr;
  std::string name;

  struct TracingInfo {
    TracingDataFormat data_format;
    std::vector<std::string> field_names;
    std::vector<TracingFieldFormat> fields;
  } tracing_info;
};

// If a recording file is generated with --trace-offcpu, we can select TraceOffCpuMode to report.
// It affects which samples are reported, and how period in each sample is calculated.
enum class TraceOffCpuMode {
  // Only report on-cpu samples, with period representing time spent on cpu.
  ON_CPU,
  // Only report off-cpu samples, with period representing time spent off cpu.
  OFF_CPU,
  // Report both on-cpu and off-cpu samples.
  ON_OFF_CPU,
  // Report on-cpu and off-cpu samples under the same event type.
  MIXED_ON_OFF_CPU,
};

static std::string TraceOffCpuModeToString(TraceOffCpuMode mode) {
  switch (mode) {
    case TraceOffCpuMode::ON_CPU:
      return "on-cpu";
    case TraceOffCpuMode::OFF_CPU:
      return "off-cpu";
    case TraceOffCpuMode::ON_OFF_CPU:
      return "on-off-cpu";
    case TraceOffCpuMode::MIXED_ON_OFF_CPU:
      return "mixed-on-off-cpu";
  }
}

static std::optional<TraceOffCpuMode> StringToTraceOffCpuMode(const std::string& s) {
  if (s == "on-cpu") {
    return TraceOffCpuMode::ON_CPU;
  }
  if (s == "off-cpu") {
    return TraceOffCpuMode::OFF_CPU;
  }
  if (s == "on-off-cpu") {
    return TraceOffCpuMode::ON_OFF_CPU;
  }
  if (s == "mixed-on-off-cpu") {
    return TraceOffCpuMode::MIXED_ON_OFF_CPU;
  }
  return std::nullopt;
}

struct TraceOffCpuData {
  std::vector<TraceOffCpuMode> supported_modes;
  std::string supported_modes_string;
  std::optional<TraceOffCpuMode> mode;
  std::unordered_map<pid_t, std::unique_ptr<SampleRecord>> thread_map;
};

}  // namespace

using UserCallback = ETMDecoder::UserCallback;
class ETMThreadTreeSimple : public ETMThreadTree {
 public:
  ETMThreadTreeSimple(ThreadTree& thread_tree) : thread_tree_(thread_tree) {}
  void DisableThreadExitRecords() override { thread_tree_.DisableThreadExitRecords(); }
  const ThreadEntry* FindThread(int tid) override { return thread_tree_.FindThread(tid); }
  const MapSet& GetKernelMaps() override { return thread_tree_.GetKernelMaps(); }

 private:
  ThreadTree& thread_tree_;
};

class ReportLib {
 public:
  ReportLib()
      : log_severity_(new android::base::ScopedLogSeverity(android::base::INFO)),
        record_filename_("perf.data"),
        current_thread_(nullptr),
        callchain_report_builder_(thread_tree_),
        record_filter_(thread_tree_),
        etm_thread_tree_(thread_tree_) {}

  bool SetLogSeverity(const char* log_level);

  bool SetSymfs(const char* symfs_dir) { return Dso::SetSymFsDir(symfs_dir); }

  bool SetRecordFile(const char* record_file) {
    if (record_file_reader_) {
      LOG(ERROR) << "recording file " << record_filename_ << " has been opened";
      return false;
    }
    record_filename_ = record_file;
    return OpenRecordFileIfNecessary();
  }

  bool SetKallsymsFile(const char* kallsyms_file);

  void ShowIpForUnknownSymbol() { thread_tree_.ShowIpForUnknownSymbol(); }
  void ShowArtFrames(bool show) {
    bool remove_art_frame = !show;
    callchain_report_builder_.SetRemoveArtFrame(remove_art_frame);
  }
  bool RemoveMethod(const char* method_name_regex) {
    return callchain_report_builder_.RemoveMethod(method_name_regex);
  }
  void MergeJavaMethods(bool merge) { callchain_report_builder_.SetConvertJITFrame(merge); }
  bool AddProguardMappingFile(const char* mapping_file) {
    return callchain_report_builder_.AddProguardMappingFile(mapping_file);
  }
  const char* GetSupportedTraceOffCpuModes();
  bool SetTraceOffCpuMode(const char* mode);
  bool SetSampleFilter(const char** filters, int filters_len);
  bool AggregateThreads(const char** thread_name_regex, int thread_name_regex_len);
  void DisableDemangle() { demangle_ = false; }

  Sample* GetNextSample();
  Event* GetEventOfCurrentSample() { return &current_event_; }
  SymbolEntry* GetSymbolOfCurrentSample() { return current_symbol_; }
  CallChain* GetCallChainOfCurrentSample() { return &current_callchain_; }
  EventCountersView* GetEventCountersOfCurrentSample() {
    event_counters_view_.nr = event_counters_.size();
    event_counters_view_.event_counter = event_counters_.data();
    return &event_counters_view_;
  }
  const char* GetTracingDataOfCurrentSample() {
    return current_tracing_data_.empty() ? nullptr : current_tracing_data_.data();
  }
  const char* GetProcessNameOfCurrentSample() {
    const ThreadEntry* thread = thread_tree_.FindThread(current_sample_.pid);
    return (thread != nullptr) ? thread->comm : "unknown";
  }

  const char* GetBuildIdForPath(const char* path);
  FeatureSection* GetFeatureSection(const char* feature_name);
  BuildIdPair* GetAllBuildIds();

  void SetCallback(UserCallback callback) { callback_ = callback; }
  DsoAddress ConvertETMAddressToVaddrInFile(uint8_t trace_id, uint64_t address);

  Thread GetThread(int tid);
  SymbolEntry* ReadSymbolsForPath(const char* path);

  uint64_t ConvertPerfTimeToHWTime(uint64_t timestamp);
  uint64_t ConvertHWTimeToPerfTime(uint64_t timestamp);

 private:
  std::unique_ptr<SampleRecord> GetNextSampleRecord();
  void ProcessSampleRecord(std::unique_ptr<Record> r);
  void ProcessSwitchRecord(std::unique_ptr<Record> r);
  bool ProcessAuxData(std::unique_ptr<Record> r);
  void AddSampleRecordToQueue(SampleRecord* r);
  bool SetCurrentSample(std::unique_ptr<SampleRecord> sample_record);
  bool SetEventCounters(const SampleRecord& r);
  const EventInfo& FindEvent(const SampleRecord& r);
  void CreateEvents();

  bool OpenRecordFileIfNecessary();
  Mapping* AddMapping(const MapEntry& map);

  std::unique_ptr<android::base::ScopedLogSeverity> log_severity_;
  std::string record_filename_;
  std::unique_ptr<RecordFileReader> record_file_reader_;
  ThreadTree thread_tree_;
  std::queue<std::unique_ptr<SampleRecord>> sample_record_queue_;
  const ThreadEntry* current_thread_;
  Sample current_sample_;
  Event current_event_;
  SymbolEntry* current_symbol_;
  CallChain current_callchain_;
  std::vector<EventCounter> event_counters_;
  EventCountersView event_counters_view_;
  std::vector<char> current_tracing_data_;
  std::vector<std::unique_ptr<Mapping>> current_mappings_;
  std::vector<CallChainEntry> callchain_entries_;
  std::string build_id_string_;
  std::vector<EventInfo> events_;
  TraceOffCpuData trace_offcpu_;
  FeatureSection feature_section_;
  std::vector<char> feature_section_data_;
  CallChainReportBuilder callchain_report_builder_;
  ThreadReportBuilder thread_report_builder_;
  std::unique_ptr<Tracing> tracing_;
  RecordFilter record_filter_;
  std::vector<BuildIdRecord> buildid_records_;
  std::vector<BuildIdPair> buildids_;

  ETMThreadTreeSimple etm_thread_tree_;
  std::unique_ptr<ETMDecoder> etm_decoder_;
  std::unique_ptr<SPEDecoder> spe_decoder_;
  UserCallback callback_;
  std::vector<uint8_t> aux_data_buffer_;
  std::string filepath_;
  std::string comm_;
  std::vector<SymbolEntry> symbols_;
  bool demangle_ = true;

  std::optional<TimeConvRecord::DataType> timeconv_;
  bool can_use_timeconv_ = true;
};

bool ReportLib::SetLogSeverity(const char* log_level) {
  android::base::LogSeverity severity;
  if (!GetLogSeverity(log_level, &severity)) {
    LOG(ERROR) << "Unknown log severity: " << log_level;
    return false;
  }
  log_severity_ = nullptr;
  log_severity_.reset(new android::base::ScopedLogSeverity(severity));
  return true;
}

bool ReportLib::SetKallsymsFile(const char* kallsyms_file) {
  std::string kallsyms;
  if (!android::base::ReadFileToString(kallsyms_file, &kallsyms)) {
    LOG(WARNING) << "Failed to read in kallsyms file from " << kallsyms_file;
    return false;
  }
  Dso::SetKallsyms(std::move(kallsyms));
  return true;
}

const char* ReportLib::GetSupportedTraceOffCpuModes() {
  if (!OpenRecordFileIfNecessary()) {
    return nullptr;
  }
  std::string& s = trace_offcpu_.supported_modes_string;
  s.clear();
  for (auto mode : trace_offcpu_.supported_modes) {
    if (!s.empty()) {
      s += ",";
    }
    s += TraceOffCpuModeToString(mode);
  }
  return s.data();
}

bool ReportLib::SetTraceOffCpuMode(const char* mode) {
  auto mode_value = StringToTraceOffCpuMode(mode);
  if (!mode_value) {
    return false;
  }
  if (!OpenRecordFileIfNecessary()) {
    return false;
  }
  auto& modes = trace_offcpu_.supported_modes;
  if (std::find(modes.begin(), modes.end(), mode_value) == modes.end()) {
    return false;
  }
  trace_offcpu_.mode = mode_value;
  return true;
}

bool ReportLib::SetSampleFilter(const char** filters, int filters_len) {
  std::vector<std::string> args;
  for (int i = 0; i < filters_len; i++) {
    args.emplace_back(filters[i]);
  }
  OptionFormatMap option_formats = GetRecordFilterOptionFormats(false);
  OptionValueMap options;
  std::vector<std::pair<OptionName, OptionValue>> ordered_options;
  if (!ConvertArgsToOptions(args, option_formats, "", &options, &ordered_options, nullptr)) {
    return false;
  }
  return record_filter_.ParseOptions(options);
}

bool ReportLib::AggregateThreads(const char** thread_name_regex, int thread_name_regex_len) {
  std::vector<std::string> regs(thread_name_regex_len);
  for (int i = 0; i < thread_name_regex_len; ++i) {
    regs[i] = thread_name_regex[i];
  }
  return thread_report_builder_.AggregateThreads(regs);
}

bool ReportLib::OpenRecordFileIfNecessary() {
  if (record_file_reader_ == nullptr) {
    record_file_reader_ = RecordFileReader::CreateInstance(record_filename_);
    if (record_file_reader_ == nullptr) {
      return false;
    }
    if (!record_file_reader_->LoadBuildIdAndFileFeatures(thread_tree_)) {
      record_file_reader_ = nullptr;
      return false;
    }
    auto& meta_info = record_file_reader_->GetMetaInfoFeature();
    if (auto it = meta_info.find("trace_offcpu"); it != meta_info.end() && it->second == "true") {
      // If recorded with --trace-offcpu, default is to report on-off-cpu samples.
      std::string event_name = GetEventNameByAttr(record_file_reader_->AttrSection()[0].attr);
      if (!android::base::StartsWith(event_name, "cpu-clock") &&
          !android::base::StartsWith(event_name, "task-clock")) {
        LOG(ERROR) << "Recording file " << record_filename_ << " is no longer supported. "
                   << "--trace-offcpu must be used with `-e cpu-clock` or `-e task-clock`.";
        record_file_reader_ = nullptr;
        return false;
      }
      trace_offcpu_.mode = TraceOffCpuMode::MIXED_ON_OFF_CPU;
      trace_offcpu_.supported_modes.push_back(TraceOffCpuMode::MIXED_ON_OFF_CPU);
      trace_offcpu_.supported_modes.push_back(TraceOffCpuMode::ON_OFF_CPU);
      trace_offcpu_.supported_modes.push_back(TraceOffCpuMode::ON_CPU);
      trace_offcpu_.supported_modes.push_back(TraceOffCpuMode::OFF_CPU);
    }
    if (!record_filter_.CheckClock(record_file_reader_->GetClockId())) {
      LOG(ERROR) << "Recording file " << record_filename_ << " doesn't match the clock of filter.";
      record_file_reader_ = nullptr;
      return false;
    }
  }
  return true;
}

Sample* ReportLib::GetNextSample() {
  if (!OpenRecordFileIfNecessary()) {
    return nullptr;
  }

  while (true) {
    std::unique_ptr<SampleRecord> r = GetNextSampleRecord();
    if (!r) {
      break;
    }
    if (SetCurrentSample(std::move(r))) {
      return &current_sample_;
    }
  }
  return nullptr;
}

std::unique_ptr<SampleRecord> ReportLib::GetNextSampleRecord() {
  while (sample_record_queue_.empty()) {
    std::unique_ptr<Record> record;
    if (!record_file_reader_->ReadRecord(record) || record == nullptr) {
      return nullptr;
    }
    thread_tree_.Update(*record);
    if (record->type() == PERF_RECORD_SAMPLE) {
      ProcessSampleRecord(std::move(record));
    } else if (record->type() == PERF_RECORD_SWITCH ||
               record->type() == PERF_RECORD_SWITCH_CPU_WIDE) {
      ProcessSwitchRecord(std::move(record));
    } else if (record->type() == PERF_RECORD_TRACING_DATA ||
               record->type() == SIMPLE_PERF_RECORD_TRACING_DATA) {
      const auto& r = *static_cast<TracingDataRecord*>(record.get());
      tracing_ = Tracing::Create(std::vector<char>(r.data, r.data + r.data_size));
      if (!tracing_) {
        return nullptr;
      }
    } else if (record->type() == PERF_RECORD_AUXTRACE_INFO) {
      const auto& auxtrace_info = static_cast<AuxTraceInfoRecord&>(*record);
      if (auxtrace_info.data->aux_type == AuxTraceInfoRecord::AUX_TYPE_SPE) {
        spe_decoder_ = SPEDecoder::Create();
      } else {
        if (!callback_) {
          LOG(ERROR) << "ETM trace found but no callback was set!";
          return nullptr;
        }

        // TIME_CONV can only be used if ts_source is 1.
        uint64_t* info = auxtrace_info.data->info;
        uint32_t nr_cpu = auxtrace_info.data->nr_cpu;
        while (nr_cpu > 0) {
          if (info[0] == AuxTraceInfoRecord::MAGIC_ETM4) {
            auto& etm4 = *reinterpret_cast<AuxTraceInfoRecord::ETM4Info<0>*>(info);
            if (auto tss = etm4.ts_source(); !tss || *tss != 1) {
              can_use_timeconv_ = false;
              break;
            }
            info += etm4.nrtrcparams + 3;
          } else if (info[0] == AuxTraceInfoRecord::MAGIC_ETE) {
            auto& ete = *reinterpret_cast<AuxTraceInfoRecord::ETEInfo<0>*>(info);
            if (auto tss = ete.ts_source(); !tss || *tss != 1) {
              can_use_timeconv_ = false;
              break;
            }
            info += ete.nrtrcparams + 3;
          } else {
            LOG(ERROR) << "unknown magic in AuxTraceInfoRecord: " << std::hex << info[0];
            return nullptr;
          }
          nr_cpu--;
        }

        etm_decoder_ = ETMDecoder::Create(auxtrace_info, etm_thread_tree_);
        if (!etm_decoder_) {
          return nullptr;
        }
        etm_decoder_->RegisterCallback(callback_);
      }
    } else if (record->type() == PERF_RECORD_AUX) {
      if (!ProcessAuxData(std::move(record))) {
        return nullptr;
      }
    } else if (record->type() == PERF_RECORD_TIME_CONV) {
      timeconv_ = *static_cast<TimeConvRecord&>(*record).data;
      // This should never happen, but check for it in case something got corrupted.
      if (timeconv_->time_mult == 0) {
        can_use_timeconv_ = false;
        LOG(INFO) << "TimeConvRecord with time_mult = 0, conversions won't work.";
      }
    }
  }
  std::unique_ptr<SampleRecord> result = std::move(sample_record_queue_.front());
  sample_record_queue_.pop();
  return result;
}

void ReportLib::ProcessSampleRecord(std::unique_ptr<Record> r) {
  auto sr = static_cast<SampleRecord*>(r.get());
  if (!trace_offcpu_.mode) {
    r.release();
    AddSampleRecordToQueue(sr);
    return;
  }
  size_t attr_index = record_file_reader_->GetAttrIndexOfRecord(sr);
  bool offcpu_sample = attr_index > 0;
  if (trace_offcpu_.mode == TraceOffCpuMode::ON_CPU) {
    if (!offcpu_sample) {
      r.release();
      AddSampleRecordToQueue(sr);
    }
    return;
  }
  uint32_t tid = sr->tid_data.tid;
  auto it = trace_offcpu_.thread_map.find(tid);
  if (it == trace_offcpu_.thread_map.end() || !it->second) {
    // If there is no previous off-cpu sample, then store the current off-cpu sample.
    if (offcpu_sample) {
      r.release();
      if (it == trace_offcpu_.thread_map.end()) {
        trace_offcpu_.thread_map[tid].reset(sr);
      } else {
        it->second.reset(sr);
      }
    }
  } else {
    // If there is a previous off-cpu sample, update its period.
    SampleRecord* prev_sr = it->second.get();
    prev_sr->period_data.period =
        (prev_sr->Timestamp() < sr->Timestamp()) ? (sr->Timestamp() - prev_sr->Timestamp()) : 1;
    it->second.release();
    AddSampleRecordToQueue(prev_sr);
    if (offcpu_sample) {
      r.release();
      it->second.reset(sr);
    }
  }
  if (!offcpu_sample && (trace_offcpu_.mode == TraceOffCpuMode::ON_OFF_CPU ||
                         trace_offcpu_.mode == TraceOffCpuMode::MIXED_ON_OFF_CPU)) {
    r.release();
    AddSampleRecordToQueue(sr);
  }
}

void ReportLib::ProcessSwitchRecord(std::unique_ptr<Record> r) {
  if (r->header.misc & PERF_RECORD_MISC_SWITCH_OUT) {
    return;
  }
  uint32_t tid = r->sample_id.tid_data.tid;
  auto it = trace_offcpu_.thread_map.find(tid);
  if (it != trace_offcpu_.thread_map.end() && it->second) {
    // If there is a previous off-cpu sample, update its period.
    SampleRecord* prev_sr = it->second.get();
    prev_sr->period_data.period =
        (prev_sr->Timestamp() < r->Timestamp()) ? (r->Timestamp() - prev_sr->Timestamp()) : 1;
    it->second.release();
    AddSampleRecordToQueue(prev_sr);
  }
}

bool ReportLib::ProcessAuxData(std::unique_ptr<Record> r) {
  AuxRecord& aux = static_cast<AuxRecord&>(*r);
  if (aux.data->aux_size > SIZE_MAX) {
    LOG(ERROR) << "invalid aux size";
    return false;
  }
  size_t aux_size = aux.data->aux_size;
  if (aux_size > 0) {
    bool error = false;
    if (!record_file_reader_->ReadAuxData(aux.Cpu(), aux.data->aux_offset, aux_size,
                                          aux_data_buffer_, error)) {
      return !error;
    }
    if (etm_decoder_) {
      return etm_decoder_->ProcessData(aux_data_buffer_.data(), aux_size, !aux.Unformatted(),
                                       aux.Cpu());
    } else if (spe_decoder_) {
      const EventAttrIds& attrs = record_file_reader_->AttrSection();
      size_t attr_id = record_file_reader_->GetAttrIndexOfRecord(&aux);
      std::vector<SpeSampleRecord> spe_samples = spe_decoder_->ProcessData(
          aux_data_buffer_.data(), aux_size, &aux.sample_id, attrs[attr_id].attr);
      for (auto& spe_sample : spe_samples) {
        auto s = std::make_unique<SpeSampleRecord>(std::move(spe_sample));
        ProcessSampleRecord(std::move(s));
      }
      return true;
    } else {
      LOG(ERROR) << "Neither ETM nor SPE Decoder has been created";
      return false;
    }
  }
  return true;
}

void ReportLib::AddSampleRecordToQueue(SampleRecord* r) {
  if (record_filter_.Check(*r)) {
    sample_record_queue_.emplace(r);
  }
}

bool ReportLib::SetCurrentSample(std::unique_ptr<SampleRecord> sample_record) {
  const SampleRecord& r = *sample_record;
  current_mappings_.clear();
  callchain_entries_.clear();
  current_sample_.ip = r.ip_data.ip;
  current_thread_ = thread_tree_.FindThreadOrNew(r.tid_data.pid, r.tid_data.tid);
  ThreadReport thread_report = thread_report_builder_.Build(*current_thread_);
  current_sample_.pid = thread_report.pid;
  current_sample_.tid = thread_report.tid;
  current_sample_.thread_comm = thread_report.thread_name;
  current_sample_.time = r.time_data.time;
  current_sample_.in_kernel = r.InKernel();
  current_sample_.cpu = r.cpu_data.cpu;
  current_sample_.period = r.period_data.period;

  size_t kernel_ip_count;
  std::vector<uint64_t> ips = r.GetCallChain(&kernel_ip_count);
  std::vector<CallChainReportEntry> report_entries =
      callchain_report_builder_.Build(current_thread_, ips, kernel_ip_count);
  if (report_entries.empty()) {
    // Skip samples with callchain fully removed by RemoveMethod().
    return false;
  }

  for (const auto& report_entry : report_entries) {
    callchain_entries_.resize(callchain_entries_.size() + 1);
    CallChainEntry& entry = callchain_entries_.back();
    entry.ip = report_entry.ip;
    if (report_entry.dso_name != nullptr) {
      entry.symbol.dso_name = report_entry.dso_name;
    } else {
      entry.symbol.dso_name = report_entry.dso->GetReportPath().data();
    }
    entry.symbol.vaddr_in_file = report_entry.vaddr_in_file;
    entry.symbol.symbol_name =
        demangle_ ? report_entry.symbol->DemangledName() : report_entry.symbol->Name();
    entry.symbol.symbol_addr = report_entry.symbol->addr;
    entry.symbol.symbol_len = report_entry.symbol->len;
    entry.symbol.mapping = AddMapping(*report_entry.map);
  }
  current_sample_.ip = callchain_entries_[0].ip;
  current_symbol_ = &(callchain_entries_[0].symbol);
  current_callchain_.nr = callchain_entries_.size() - 1;
  current_callchain_.entries = &callchain_entries_[1];
  const EventInfo& event = FindEvent(r);
  current_event_.name = event.name.c_str();
  current_event_.tracing_data_format = event.tracing_info.data_format;
  if (current_event_.tracing_data_format.size > 0u && (r.sample_type & PERF_SAMPLE_RAW)) {
    if (r.raw_data.size < current_event_.tracing_data_format.size) {
      LOG(ERROR) << "invalid raw data size for tracing data format";
      return false;
    }
    current_tracing_data_.assign(r.raw_data.data, r.raw_data.data + r.raw_data.size);
  } else {
    current_tracing_data_.clear();
  }
  if (!SetEventCounters(r)) {
    return false;
  }
  return true;
}

bool ReportLib::SetEventCounters(const SampleRecord& r) {
  const std::vector<uint64_t>& ids = r.read_data.ids;
  const std::vector<uint64_t>& counts = r.read_data.counts;
  if (ids.size() != counts.size()) {
    LOG(ERROR) << "mismatched ids and counts size";
    return false;
  }

  event_counters_.clear();
  for (size_t i = 0; i < ids.size(); i++) {
    uint64_t event_id = ids[i];
    uint64_t count = counts[i];
    std::optional<size_t> attr_index = record_file_reader_->GetAttrIndexByEventId(event_id);
    if (!attr_index) {
      LOG(ERROR) << "Failed to find event name for event id " << event_id;
      continue;
    }

    event_counters_.emplace_back(events_[*attr_index].name.c_str(), event_id, count);
  }
  return true;
}

const EventInfo& ReportLib::FindEvent(const SampleRecord& r) {
  if (events_.empty()) {
    CreateEvents();
  }
  if (trace_offcpu_.mode == TraceOffCpuMode::MIXED_ON_OFF_CPU) {
    // To mix on-cpu and off-cpu samples, pretend they are from the same event type.
    // Otherwise, some report scripts may split them.
    return events_[0];
  }
  size_t attr_index = record_file_reader_->GetAttrIndexOfRecord(&r);
  if (IsSpeEventName(events_[attr_index].name)) {
    if (r.IsSpeSampleRecord()) {
      const SpeSampleRecord& spe_record = static_cast<const SpeSampleRecord&>(r);
      uint64_t index = spe_record.GetSpeEventId();
      if ((attr_index + index) < events_.size()) {
        return events_[attr_index + index];
      } else {
        LOG(ERROR) << "Invalid SPE event id, attribute index: " << attr_index
                   << " event id: " << index << "; size of events array: " << events_.size();
      }
    } else {
      LOG(ERROR) << "Expected SpeSampleRecord for SPE event: " << events_[attr_index].name;
    }
  }
  return events_[attr_index];
}

void ReportLib::CreateEvents() {
  const EventAttrIds& attrs = record_file_reader_->AttrSection();
  events_.resize(attrs.size());
  for (size_t i = 0; i < attrs.size(); ++i) {
    events_[i].attr = attrs[i].attr;
    events_[i].name = GetEventNameByAttr(events_[i].attr);
    if (IsSpeEventName(events_[i].name)) {
      // In case of SPE just one perf_event_open syscall is sent to the kernel to enable SPE,
      // unlike with PMUs where each event is enabled with a separate syscall.
      // For SPE all events are enabled by default. Some can be filtered with the config parameters
      // while issuing the record command but at this point we can't tell which events will have
      // samples and which won't.
      // To be able to display the records separately for each event, we need to replicate the
      // single syscall attribute to all possible events.
      // SPE event attribute is already the last in the list, pop that and add the new attributes.
      if (i != (events_.size() - 1)) {
        // Event attributes should be already sorted when they were read out from perf.data file.
        LOG(ERROR) << "SPE should be the last in the list!";
      } else {
        spe_perf_event_attr_with_name spe_attr = ReplicateSpeEventAttr(events_[i].attr);
        events_.pop_back();
        events_.resize(events_.size() + spe_attr.attr.size());
        for (size_t spe_event_offset = 0; spe_event_offset < spe_attr.attr.size();
             spe_event_offset++) {
          events_[i + spe_event_offset].attr = spe_attr.attr[spe_event_offset];
          events_[i + spe_event_offset].name = spe_attr.attr_name[spe_event_offset];
        }
      }
    }
  }

  // Second pass to populate tracing_info.
  // We must do this in a second pass because:
  // 1. Replicated SPE events (added in the first pass) would be missed if we populated
  //    tracing_info in the first loop (which only iterates up to the original attrs.size()).
  // 2. Resizing events_ in the first pass can reallocate the vector. By populating
  //    tracing_info only after all resizes are done, we ensure that internal pointers
  //    (like fields pointing to tracing_info.fields) are not invalidated by reallocation.
  for (size_t i = 0; i < events_.size(); ++i) {
    EventInfo::TracingInfo& tracing_info = events_[i].tracing_info;
    tracing_info.data_format.size = 0;
    tracing_info.data_format.field_count = 0;
    tracing_info.data_format.fields = nullptr;

    if (events_[i].attr.type == PERF_TYPE_TRACEPOINT && tracing_) {
      std::optional<TracingFormat> opt_format =
          tracing_->GetTracingFormatHavingId(events_[i].attr.config);
      if (!opt_format.has_value() || opt_format.value().fields.empty()) {
        continue;
      }
      const TracingFormat& format = opt_format.value();
      tracing_info.field_names.resize(format.fields.size());
      tracing_info.fields.resize(format.fields.size());
      for (size_t k = 0; k < format.fields.size(); ++k) {
        tracing_info.field_names[k] = format.fields[k].name;
        TracingFieldFormat& field = tracing_info.fields[k];
        field.name = tracing_info.field_names[k].c_str();
        field.offset = format.fields[k].offset;
        field.elem_size = format.fields[k].elem_size;
        field.elem_count = format.fields[k].elem_count;
        field.is_signed = format.fields[k].is_signed;
        field.is_dynamic = format.fields[k].is_dynamic;
      }
      TracingFieldFormat& field = tracing_info.fields.back();
      tracing_info.data_format.size = field.offset + field.elem_size * field.elem_count;
      tracing_info.data_format.field_count = tracing_info.fields.size();
      tracing_info.data_format.fields = &tracing_info.fields[0];
    }
  }
}

Mapping* ReportLib::AddMapping(const MapEntry& map) {
  current_mappings_.emplace_back(std::unique_ptr<Mapping>(new Mapping));
  Mapping* mapping = current_mappings_.back().get();
  mapping->start = map.start_addr;
  mapping->end = map.start_addr + map.len;
  mapping->pgoff = map.pgoff;
  return mapping;
}

const char* ReportLib::GetBuildIdForPath(const char* path) {
  if (!OpenRecordFileIfNecessary()) {
    build_id_string_.clear();
    return build_id_string_.c_str();
  }
  BuildId build_id = Dso::FindExpectedBuildIdForPath(path);
  if (build_id.IsEmpty()) {
    build_id_string_.clear();
  } else {
    build_id_string_ = build_id.ToString();
  }
  return build_id_string_.c_str();
}

FeatureSection* ReportLib::GetFeatureSection(const char* feature_name) {
  if (!OpenRecordFileIfNecessary()) {
    return nullptr;
  }
  int feature = PerfFileFormat::GetFeatureId(feature_name);
  if (feature == -1 || !record_file_reader_->ReadFeatureSection(feature, &feature_section_data_)) {
    return nullptr;
  }
  feature_section_.data = feature_section_data_.data();
  feature_section_.data_size = feature_section_data_.size();
  return &feature_section_;
}

BuildIdPair* ReportLib::GetAllBuildIds() {
  if (!OpenRecordFileIfNecessary()) {
    return nullptr;
  }
  buildid_records_.clear();
  buildid_records_ = record_file_reader_->ReadBuildIdFeature();
  if (buildid_records_.empty()) {
    return nullptr;
  }
  buildids_.clear();
  buildids_.reserve(buildid_records_.size() + 1);
  for (const auto& r : buildid_records_) {
    buildids_.emplace_back(r.build_id.Data(), r.filename);
  }
  buildids_.emplace_back(nullptr, nullptr);
  return buildids_.data();
}

DsoAddress ReportLib::ConvertETMAddressToVaddrInFile(uint8_t trace_id, uint64_t address) {
  if (!etm_decoder_) {
    LOG(ERROR) << "ETMDecoder was not created yet!";
    return DsoAddress{.path = nullptr, .offset = 0};
  }
  const simpleperf::MapEntry* e = etm_decoder_->FindMap(trace_id, address);
  if (e) {
    filepath_ = e->dso->Path();
    return DsoAddress{.path = filepath_.c_str(), .offset = e->GetVaddrInFile(address)};
  } else {
    return DsoAddress{.path = nullptr, .offset = address};
  }
}

Thread ReportLib::GetThread(int tid) {
  Thread result{.pid = -1, .tid = -1, .comm = nullptr};
  ThreadEntry* thread = thread_tree_.FindThread(tid);
  if (thread) {
    comm_ = thread->comm;
    result.pid = thread->pid;
    result.tid = thread->tid;
    result.comm = comm_.c_str();
  }
  return result;
}

SymbolEntry* ReportLib::ReadSymbolsForPath(const char* path) {
  std::string filename(path);
  Dso* dso = thread_tree_.FindUserDso(filename);
  if (!dso) {
    return nullptr;
  }
  dso->LoadSymbols();
  auto symbols = dso->GetSymbols();

  symbols_.clear();
  symbols_.reserve(symbols.size() + 1);
  for (auto& symbol : symbols) {
    symbols_.emplace_back(nullptr, 0, demangle_ ? symbol.DemangledName() : symbol.Name(),
                          symbol.addr, symbol.len, nullptr);
  }
  symbols_.emplace_back(nullptr, 0, nullptr, 0, 0, nullptr);
  return symbols_.data();
}

uint64_t ReportLib::ConvertPerfTimeToHWTime(uint64_t timestamp) {
  if (!can_use_timeconv_ || !timeconv_) return 0;

  uint64_t time = timestamp - timeconv_->time_zero;
  uint64_t quot = time / timeconv_->time_mult;
  uint64_t rem = time % timeconv_->time_mult;
  uint64_t hw_ts =
      (quot << timeconv_->time_shift) + (rem << timeconv_->time_shift) / timeconv_->time_mult;
  return hw_ts;
}

uint64_t ReportLib::ConvertHWTimeToPerfTime(uint64_t timestamp) {
  if (!can_use_timeconv_ || !timeconv_) return 0;

  if (timeconv_->cap_user_time_short) {
    timestamp =
        timeconv_->time_cycles + ((timestamp - timeconv_->time_cycles) & timeconv_->time_mask);
  }

  uint64_t quot = timestamp >> timeconv_->time_shift;
  uint64_t rem = timestamp & ((uint64_t(1) << timeconv_->time_shift) - 1);
  uint64_t perf_time = timeconv_->time_zero + quot * timeconv_->time_mult +
                       ((rem * timeconv_->time_mult) >> timeconv_->time_shift);
  return perf_time;
}

}  // namespace simpleperf

using ReportLib = simpleperf::ReportLib;

extern "C" {

// Create a new instance,
// pass the instance to the other functions below.
SIMPLEPERF_EXPORT ReportLib* CreateReportLib();
SIMPLEPERF_EXPORT void DestroyReportLib(ReportLib* report_lib);

// Set log severity, different levels are:
// verbose, debug, info, warning, error, fatal.
SIMPLEPERF_EXPORT bool SetLogSeverity(ReportLib* report_lib, const char* log_level);
SIMPLEPERF_EXPORT bool SetSymfs(ReportLib* report_lib, const char* symfs_dir);
SIMPLEPERF_EXPORT bool SetRecordFile(ReportLib* report_lib, const char* record_file);
SIMPLEPERF_EXPORT bool SetKallsymsFile(ReportLib* report_lib, const char* kallsyms_file);
SIMPLEPERF_EXPORT void ShowIpForUnknownSymbol(ReportLib* report_lib);
SIMPLEPERF_EXPORT void ShowArtFrames(ReportLib* report_lib, bool show);
SIMPLEPERF_EXPORT bool RemoveMethod(ReportLib* report_lib, const char* method_name_regex);
SIMPLEPERF_EXPORT void MergeJavaMethods(ReportLib* report_lib, bool merge);
SIMPLEPERF_EXPORT bool AddProguardMappingFile(ReportLib* report_lib, const char* mapping_file);
SIMPLEPERF_EXPORT const char* GetSupportedTraceOffCpuModes(ReportLib* report_lib);
SIMPLEPERF_EXPORT bool SetTraceOffCpuMode(ReportLib* report_lib, const char* mode);
SIMPLEPERF_EXPORT bool SetSampleFilter(ReportLib* report_lib, const char** filters,
                                       int filters_len);
SIMPLEPERF_EXPORT bool AggregateThreads(ReportLib* report_lib, const char** thread_name_regex,
                                        int thread_name_regex_len);
SIMPLEPERF_EXPORT void DisableDemangle(ReportLib* report_lib);

SIMPLEPERF_EXPORT Sample* GetNextSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT Event* GetEventOfCurrentSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT SymbolEntry* GetSymbolOfCurrentSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT CallChain* GetCallChainOfCurrentSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT EventCountersView* GetEventCountersOfCurrentSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT const char* GetTracingDataOfCurrentSample(ReportLib* report_lib);
SIMPLEPERF_EXPORT const char* GetProcessNameOfCurrentSample(ReportLib* report_lib);

SIMPLEPERF_EXPORT const char* GetBuildIdForPath(ReportLib* report_lib, const char* path);
SIMPLEPERF_EXPORT FeatureSection* GetFeatureSection(ReportLib* report_lib,
                                                    const char* feature_name);
SIMPLEPERF_EXPORT BuildIdPair* GetAllBuildIds(ReportLib* report_lib);

SIMPLEPERF_EXPORT void SetETMCallback(ReportLib* report_lib,
                                      void (*callback)(const uint8_t, const void*));
SIMPLEPERF_EXPORT DsoAddress ConvertETMAddressToVaddrInFile(ReportLib* report_lib, uint8_t trace_id,
                                                            uint64_t address);
SIMPLEPERF_EXPORT Thread GetThread(ReportLib* report_lib, int tid);
SIMPLEPERF_EXPORT SymbolEntry* ReadSymbolsForPath(ReportLib* report_lib, const char* path);

SIMPLEPERF_EXPORT uint64_t ConvertPerfTimeToHWTime(ReportLib* report_lib, uint64_t timestamp);
SIMPLEPERF_EXPORT uint64_t ConvertHWTimeToPerfTime(ReportLib* report_lib, uint64_t timestamp);
}

// Exported methods working with a client created instance
ReportLib* CreateReportLib() {
  return new ReportLib();
}

void DestroyReportLib(ReportLib* report_lib) {
  delete report_lib;
}

bool SetLogSeverity(ReportLib* report_lib, const char* log_level) {
  return report_lib->SetLogSeverity(log_level);
}

bool SetSymfs(ReportLib* report_lib, const char* symfs_dir) {
  return report_lib->SetSymfs(symfs_dir);
}

bool SetRecordFile(ReportLib* report_lib, const char* record_file) {
  return report_lib->SetRecordFile(record_file);
}

void ShowIpForUnknownSymbol(ReportLib* report_lib) {
  return report_lib->ShowIpForUnknownSymbol();
}

void ShowArtFrames(ReportLib* report_lib, bool show) {
  return report_lib->ShowArtFrames(show);
}

bool RemoveMethod(ReportLib* report_lib, const char* method_name_regex) {
  return report_lib->RemoveMethod(method_name_regex);
}

void MergeJavaMethods(ReportLib* report_lib, bool merge) {
  return report_lib->MergeJavaMethods(merge);
}

bool SetKallsymsFile(ReportLib* report_lib, const char* kallsyms_file) {
  return report_lib->SetKallsymsFile(kallsyms_file);
}

bool AddProguardMappingFile(ReportLib* report_lib, const char* mapping_file) {
  return report_lib->AddProguardMappingFile(mapping_file);
}

const char* GetSupportedTraceOffCpuModes(ReportLib* report_lib) {
  return report_lib->GetSupportedTraceOffCpuModes();
}

bool SetTraceOffCpuMode(ReportLib* report_lib, const char* mode) {
  return report_lib->SetTraceOffCpuMode(mode);
}

bool SetSampleFilter(ReportLib* report_lib, const char** filters, int filters_len) {
  return report_lib->SetSampleFilter(filters, filters_len);
}

bool AggregateThreads(ReportLib* report_lib, const char** thread_name_regex,
                      int thread_name_regex_len) {
  return report_lib->AggregateThreads(thread_name_regex, thread_name_regex_len);
}

void DisableDemangle(ReportLib* report_lib) {
  report_lib->DisableDemangle();
}

Sample* GetNextSample(ReportLib* report_lib) {
  return report_lib->GetNextSample();
}

Event* GetEventOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetEventOfCurrentSample();
}

SymbolEntry* GetSymbolOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetSymbolOfCurrentSample();
}

CallChain* GetCallChainOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetCallChainOfCurrentSample();
}

EventCountersView* GetEventCountersOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetEventCountersOfCurrentSample();
}

const char* GetTracingDataOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetTracingDataOfCurrentSample();
}

const char* GetProcessNameOfCurrentSample(ReportLib* report_lib) {
  return report_lib->GetProcessNameOfCurrentSample();
}

const char* GetBuildIdForPath(ReportLib* report_lib, const char* path) {
  return report_lib->GetBuildIdForPath(path);
}

FeatureSection* GetFeatureSection(ReportLib* report_lib, const char* feature_name) {
  return report_lib->GetFeatureSection(feature_name);
}

BuildIdPair* GetAllBuildIds(ReportLib* report_lib) {
  return report_lib->GetAllBuildIds();
}

void SetETMCallback(ReportLib* report_lib, void (*callback)(const uint8_t, const void*)) {
  report_lib->SetCallback(callback);
}

DsoAddress ConvertETMAddressToVaddrInFile(ReportLib* report_lib, uint8_t trace_id,
                                          uint64_t address) {
  return report_lib->ConvertETMAddressToVaddrInFile(trace_id, address);
}

Thread GetThread(ReportLib* report_lib, int tid) {
  return report_lib->GetThread(tid);
}

SymbolEntry* ReadSymbolsForPath(ReportLib* report_lib, const char* path) {
  return report_lib->ReadSymbolsForPath(path);
}

uint64_t ConvertPerfTimeToHWTime(ReportLib* report_lib, uint64_t timestamp) {
  return report_lib->ConvertPerfTimeToHWTime(timestamp);
}

uint64_t ConvertHWTimeToPerfTime(ReportLib* report_lib, uint64_t timestamp) {
  return report_lib->ConvertHWTimeToPerfTime(timestamp);
}
