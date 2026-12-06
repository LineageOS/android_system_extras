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

#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <string>
#include <thread>

#include <android-base/parseint.h>
#include <android-base/strings.h>

#include "BranchListFile.h"
#include "ETMDecoder.h"
#include "RegEx.h"
#include "cmd_inject_impl.h"
#include "command.h"
#include "record_file.h"
#include "thread_tree.h"
#include "utils/cpu_thread_utils.h"
#include "utils/math_utils.h"

namespace simpleperf {

namespace {

using AddrPair = std::pair<uint64_t, uint64_t>;

struct AddrPairHash {
  size_t operator()(const AddrPair& ap) const noexcept {
    size_t seed = 0;
    HashCombine(seed, ap.first);
    HashCombine(seed, ap.second);
    return seed;
  }
};

enum class OutputFormat {
  AutoFDO,
  BOLT,
  BranchList,
};

struct AutoFDOBinaryInfo {
  std::vector<ElfSegment> executable_segments;
  std::unordered_map<uint64_t, uint64_t> address_count_map;
  std::unordered_map<AddrPair, uint64_t, AddrPairHash> range_count_map;
  std::unordered_map<AddrPair, uint64_t, AddrPairHash> branch_count_map;

  void GetExecutableSegments(const Dso* dso) {
    CHECK(executable_segments.empty());
    ElfStatus status;
    auto elf = ElfFile::Open(dso->GetDebugFilePath(), &status);
    if (!elf) {
      return;
    }
    if (dso->type() == DSO_KERNEL_MODULE) {
      // A kernel module file doesn't have program header. So create a fake one for .text section.
      for (const auto& section : elf->GetSectionHeader()) {
        if (section.name == ".text") {
          executable_segments.resize(1);
          auto& segment = executable_segments.back();
          segment.vaddr = section.vaddr;
          segment.file_offset = section.file_offset;
          segment.file_size = section.size;
          segment.is_executable = true;
          segment.is_load = true;
        }
      }
    } else {
      executable_segments = elf->GetProgramHeader();
      auto not_executable = [](const ElfSegment& s) { return !s.is_executable; };
      executable_segments.erase(
          std::remove_if(executable_segments.begin(), executable_segments.end(), not_executable),
          executable_segments.end());
    }
  }

  void AddAddress(uint64_t addr) { OverflowSafeAdd(address_count_map[addr], 1); }

  void AddRange(uint64_t begin, uint64_t end) {
    OverflowSafeAdd(range_count_map[std::make_pair(begin, end)], 1);
  }

  void AddBranch(uint64_t from, uint64_t to, uint64_t count = 1) {
    OverflowSafeAdd(branch_count_map[std::make_pair(from, to)], count);
  }

  void AddInstrRange(const ETMInstrRange& instr_range) {
    uint64_t total_count = instr_range.branch_taken_count;
    OverflowSafeAdd(total_count, instr_range.branch_not_taken_count);
    OverflowSafeAdd(range_count_map[AddrPair(instr_range.start_addr, instr_range.end_addr)],
                    total_count);
    if (instr_range.branch_taken_count > 0) {
      OverflowSafeAdd(branch_count_map[AddrPair(instr_range.end_addr, instr_range.branch_to_addr)],
                      instr_range.branch_taken_count);
    }
  }

  void Merge(const AutoFDOBinaryInfo& other) {
    for (const auto& p : other.address_count_map) {
      auto res = address_count_map.emplace(p.first, p.second);
      if (!res.second) {
        OverflowSafeAdd(res.first->second, p.second);
      }
    }
    for (const auto& p : other.range_count_map) {
      auto res = range_count_map.emplace(p.first, p.second);
      if (!res.second) {
        OverflowSafeAdd(res.first->second, p.second);
      }
    }
    for (const auto& p : other.branch_count_map) {
      auto res = branch_count_map.emplace(p.first, p.second);
      if (!res.second) {
        OverflowSafeAdd(res.first->second, p.second);
      }
    }
  }

  std::optional<uint64_t> VaddrToOffset(uint64_t vaddr) const {
    for (const auto& segment : executable_segments) {
      if (segment.vaddr <= vaddr && vaddr < segment.vaddr + segment.file_size) {
        return vaddr - segment.vaddr + segment.file_offset;
      }
    }
    return std::nullopt;
  }
};

using AutoFDOBinaryCallback = std::function<void(const BinaryKey&, AutoFDOBinaryInfo&)>;
using ETMBinaryCallback = std::function<void(const BinaryKey&, ETMBinary&, AddrType)>;
using LBRDataCallback = std::function<void(LBRData&, AddrType)>;

// Base class for reading perf.data and generating AutoFDO or branch list data.
class PerfDataReader {
 public:
  static std::string GetDataType(RecordFileReader& reader) {
    const EventAttrIds& attrs = reader.AttrSection();
    if (attrs.size() != 1) {
      return "unknown";
    }
    const perf_event_attr& attr = attrs[0].attr;
    if (IsEtmEventName(GetEventNameByAttr(attr))) {
      return "etm";
    }
    if (attr.sample_type & PERF_SAMPLE_BRANCH_STACK) {
      return "lbr";
    }
    return "unknown";
  }

  PerfDataReader(std::unique_ptr<RecordFileReader> reader, const RegEx* binary_name_regex)
      : reader_(std::move(reader)),
        binary_filter_(binary_name_regex),
        process_filter_(thread_tree_) {}
  virtual ~PerfDataReader() {}

  std::string GetDataType() const { return GetDataType(*reader_); }

  bool SetProcessFilter(bool exclude_perf,
                        const std::vector<std::unique_ptr<RegEx>>& exclude_process_names,
                        bool only_profileable_app) {
    const auto& info_map = reader_->GetMetaInfoFeature();
    if (exclude_perf) {
      auto it = info_map.find("recording_process");
      if (it == info_map.end()) {
        LOG(ERROR) << reader_->FileName() << " doesn't support --exclude-perf";
        return false;
      }
      int pid;
      if (!android::base::ParseInt(it->second, &pid, 0)) {
        LOG(ERROR) << "invalid recording_process " << it->second << " in " << reader_->FileName();
        return false;
      }
      process_filter_.ExcludeProcess({pid});
    }

    if (!exclude_process_names.empty()) {
      process_filter_.ExcludeProcessNames(exclude_process_names);
    }

    if (only_profileable_app) {
      if (auto it = info_map.find("app_uid_map"); it != info_map.end()) {
        for (const std::string& entry : android::base::Split(it->second, ";")) {
          auto pos = entry.find(':');
          if (pos == std::string::npos) {
            continue;
          }
          uint32_t uid;
          if (!android::base::ParseUint(entry.substr(0, pos), &uid)) {
            continue;
          }
          if (!binary_key_builder_.IsProfileableAppUid(uid)) {
            if (auto pids = GetTidsFromString(entry.substr(pos + 1), false); pids.has_value()) {
              process_filter_.ExcludeProcess(pids.value());
            }
          }
        }
      }
    }
    return true;
  }

  void AddCallback(const AutoFDOBinaryCallback& callback) { autofdo_callback_ = callback; }
  void AddCallback(const ETMBinaryCallback& callback) { etm_binary_callback_ = callback; }
  void AddCallback(const LBRDataCallback& callback) { lbr_data_callback_ = callback; }
  void SetReadVersionCode(bool read_version_code) {
    binary_key_builder_.SetReadVersionCode(read_version_code);
  }

  virtual bool Read() {
    if (!reader_->LoadBuildIdAndFileFeatures(thread_tree_)) {
      return false;
    }
    if (reader_->HasFeature(PerfFileFormat::FEAT_INIT_MAP)) {
      if (!reader_->ReadInitMapFeature([this](auto r) { return ProcessRecord(*r); })) {
        return false;
      }
    }
    if (!reader_->ReadDataSection([this](auto r) { return ProcessRecord(*r); })) {
      return false;
    }
    return PostProcess();
  }

 protected:
  virtual bool ProcessRecord(Record& r) = 0;
  virtual bool PostProcess() = 0;

  void ProcessAutoFDOBinaryInfo() {
    binary_key_builder_.SetRequireBuildId(true);
    for (auto& p : autofdo_binary_map_) {
      Dso* dso = p.first;
      AutoFDOBinaryInfo& binary = p.second;
      binary.GetExecutableSegments(dso);
      autofdo_callback_(binary_key_builder_.Build(dso), binary);
    }
  }

  const std::string data_type_;
  std::unique_ptr<RecordFileReader> reader_;
  BinaryFilter binary_filter_;
  BinaryKeyBuilder binary_key_builder_;

  ThreadTree thread_tree_;
  ProcessFilter process_filter_;
  AutoFDOBinaryCallback autofdo_callback_;
  ETMBinaryCallback etm_binary_callback_;
  LBRDataCallback lbr_data_callback_;
  // Store results for AutoFDO.
  std::unordered_map<Dso*, AutoFDOBinaryInfo> autofdo_binary_map_;
};

class ETMThreadTreeWithFilter : public ETMThreadTree {
 public:
  ETMThreadTreeWithFilter(ThreadTree& thread_tree, const ProcessFilter& process_filter)
      : thread_tree_(thread_tree), process_filter_(process_filter) {}

  void DisableThreadExitRecords() override { thread_tree_.DisableThreadExitRecords(); }

  const ThreadEntry* FindThread(int tid) override {
    const ThreadEntry* thread = thread_tree_.FindThread(tid);
    if (thread != nullptr && process_filter_.ShouldExcludePid(thread->pid)) {
      return nullptr;
    }
    return thread;
  }

  const MapSet& GetKernelMaps() override { return thread_tree_.GetKernelMaps(); }

 private:
  ThreadTree& thread_tree_;
  const ProcessFilter& process_filter_;
};

// Convert ETMBinary or LBRData into AutoFDOBinaryInfo.
class BranchListToAutoFDOConverter {
 public:
  static std::unique_ptr<Dso> CreateDso(const BinaryKey& key, DsoType dso_type) {
    BuildId build_id = key.build_id;
    std::unique_ptr<Dso> dso;
    if (dso_type == DSO_KERNEL_MODULE) {
      const auto& module_info = key.kernel_module_info;
      auto module_dso = std::make_unique<KernelModuleDso>(key.path, module_info.memory_start,
                                                          module_info.memory_end, nullptr);
      module_dso->SetFirstSymbolInMemory(Symbol(module_info.memory_symbol_name,
                                                module_info.memory_symbol_addr,
                                                module_info.memory_symbol_len));
      module_dso->FindDebugFilePath(build_id);
      dso.reset(module_dso.release());

    } else {
      dso = Dso::CreateDsoWithBuildId(dso_type, key.path, build_id);
    }
    if (dso && CheckBuildId(dso.get(), key.build_id)) {
      return dso;
    }
    // Log at DEBUG level to avoid flooding the host log.
    // Using LOG(INFO) can overwhelm the output with expected "not found" messages.
    LOG(DEBUG) << "Not found debug binary for " << key.path << " with build id " << key.build_id;
    return nullptr;
  }

  std::unique_ptr<AutoFDOBinaryInfo> Convert(const BinaryKey& key, ETMBinary& binary,
                                             AddrType addr_type) {
    std::unique_ptr<Dso> dso = CreateDso(key, binary.dso_type);
    if (!dso) {
      return nullptr;
    }
    std::unique_ptr<AutoFDOBinaryInfo> autofdo_binary(new AutoFDOBinaryInfo);
    autofdo_binary->GetExecutableSegments(dso.get());

    if (dso->type() == DSO_KERNEL) {
      CHECK_EQ(key.kernel_info.kernel_start_addr, 0u);
    }

    auto process_instr_range = [&](const ETMInstrRange& range) {
      autofdo_binary->AddInstrRange(range);
    };

    auto result =
        ConvertETMBranchMapToInstrRanges(dso.get(), binary.GetOrderedBranchMap(),
                                         addr_type == AddrType::FILE_OFFSET, process_instr_range);
    if (!result.has_value()) {
      LOG(WARNING) << "failed to build instr ranges for binary " << dso->Path() << ": "
                   << result.error();
      return nullptr;
    }
    return autofdo_binary;
  }

  std::optional<std::vector<AutoFDOBinaryInfo>> Convert(const LBRData& lbr_data,
                                                        const std::vector<Dso*>& dsos,
                                                        AddrType addr_type) {
    std::vector<AutoFDOBinaryInfo> binaries(lbr_data.binaries.size());

    for (const LBRSample& sample : lbr_data.samples) {
      if (sample.binary_id != 0) {
        if (sample.binary_id > binaries.size()) {
          LOG(ERROR) << "binary_id out of range";
          return std::nullopt;
        }
        std::optional<uint64_t> addr =
            TranslateAddr(sample.binary_id, sample.addr_in_file, dsos, addr_type);
        if (addr) {
          binaries[sample.binary_id - 1].AddAddress(addr.value());
        }
      }

      auto seq_opt = BuildAddrSequence(sample, dsos, addr_type, binaries.size());
      if (!seq_opt) {
        return std::nullopt;
      }
      const auto& seq = seq_opt.value();

      for (size_t i = 1; i < seq.size(); ++i) {
        const LBRAddrInfo& curr = seq[i];
        const LBRAddrInfo& prev = seq[i - 1];

        if (curr.relation == AddrRelation::JUMPED_FROM) {
          if (prev.IsValid() && curr.IsValid() && prev.binary_id == curr.binary_id) {
            binaries[prev.binary_id - 1].AddBranch(prev.vaddr.value(), curr.vaddr.value());
          }
        } else if (curr.relation == AddrRelation::EXECUTED_FROM) {
          if (prev.IsValid() && curr.IsValid() && prev.binary_id == curr.binary_id) {
            uint64_t begin = prev.vaddr.value();
            uint64_t end = curr.vaddr.value();
            // Skip bogus LBR data using the same limit (1MB) as the AutoFDO tool.
            if (end >= begin && end - begin <= (1 << 20)) {
              binaries[prev.binary_id - 1].AddRange(begin, end);
            }
          }
        }
      }
    }
    return binaries;
  }

 private:
  enum class AddrRelation {
    NONE,
    EXECUTED_FROM,
    JUMPED_FROM,
  };

  struct LBRAddrInfo {
    uint32_t binary_id = 0;
    std::optional<uint64_t> vaddr;
    AddrRelation relation = AddrRelation::NONE;

    bool IsValid() const { return binary_id != 0 && vaddr.has_value(); }
  };

  static std::optional<uint64_t> TranslateAddr(uint32_t binary_id, uint64_t addr,
                                               const std::vector<Dso*>& dsos, AddrType addr_type) {
    if (addr == 0) {
      return std::nullopt;
    }
    if (addr_type == AddrType::FILE_OFFSET) {
      if (binary_id != 0 && binary_id <= dsos.size()) {
        Dso* dso = dsos[binary_id - 1];
        if (dso != nullptr) {
          return dso->FileOffsetToVaddrInFile(addr);
        }
      }
      return std::nullopt;
    }
    return addr;
  }

  std::optional<std::vector<LBRAddrInfo>> BuildAddrSequence(const LBRSample& sample,
                                                            const std::vector<Dso*>& dsos,
                                                            AddrType addr_type,
                                                            size_t num_binaries) {
    std::vector<LBRAddrInfo> seq;
    for (int i = static_cast<int>(sample.branches.size()) - 1; i >= 0; --i) {
      const LBRBranch& branch = sample.branches[i];

      if (branch.from_binary_id > num_binaries || branch.to_binary_id > num_binaries) {
        LOG(ERROR) << "binary_id out of range";
        return std::nullopt;
      }

      LBRAddrInfo from_info;
      from_info.binary_id = branch.from_binary_id;
      from_info.vaddr =
          TranslateAddr(branch.from_binary_id, branch.from_addr_in_file, dsos, addr_type);
      from_info.relation = seq.empty() ? AddrRelation::NONE : AddrRelation::EXECUTED_FROM;
      seq.push_back(from_info);

      LBRAddrInfo to_info;
      to_info.binary_id = branch.to_binary_id;
      to_info.vaddr = TranslateAddr(branch.to_binary_id, branch.to_addr_in_file, dsos, addr_type);
      to_info.relation = AddrRelation::JUMPED_FROM;
      seq.push_back(to_info);
    }
    return seq;
  }

  static bool CheckBuildId(Dso* dso, const BuildId& expected_build_id) {
    if (expected_build_id.IsEmpty()) {
      return true;
    }
    BuildId build_id;
    return GetBuildIdFromDsoPath(dso->GetDebugFilePath(), &build_id) &&
           build_id == expected_build_id;
  }
};

// Read perf.data with ETM data and generate AutoFDO or branch list data.
class ETMPerfDataReader : public PerfDataReader {
 public:
  ETMPerfDataReader(std::unique_ptr<RecordFileReader> reader, const RegEx* binary_name_regex,
                    ETMDumpOption etm_dump_option)
      : PerfDataReader(std::move(reader), binary_name_regex),
        etm_dump_option_(etm_dump_option),
        etm_thread_tree_(thread_tree_, process_filter_) {}

  bool Read() override {
    if (reader_->HasFeature(PerfFileFormat::FEAT_ETM_BRANCH_LIST)) {
      return ProcessETMBranchListFeature();
    }
    return PerfDataReader::Read();
  }

 private:
  bool ProcessRecord(Record& r) override {
    thread_tree_.Update(r);
    if (r.type() == PERF_RECORD_AUXTRACE_INFO) {
      etm_decoder_ = ETMDecoder::Create(static_cast<AuxTraceInfoRecord&>(r), etm_thread_tree_);
      if (!etm_decoder_) {
        return false;
      }
      etm_decoder_->EnableDump(etm_dump_option_);
      if (autofdo_callback_) {
        etm_decoder_->RegisterCallback(
            [this](const ETMInstrRange& range) { ProcessInstrRange(range); });
      } else if (etm_binary_callback_) {
        etm_decoder_->RegisterCallback(
            [this](const ETMBranchList& branch) { ProcessETMBranchList(branch); });
      }
    } else if (r.type() == PERF_RECORD_AUX) {
      AuxRecord& aux = static_cast<AuxRecord&>(r);
      if (aux.data->aux_size > SIZE_MAX) {
        LOG(ERROR) << "invalid aux size";
        return false;
      }
      size_t aux_size = aux.data->aux_size;
      if (aux_size > 0) {
        bool error = false;
        if (!reader_->ReadAuxData(aux.Cpu(), aux.data->aux_offset, aux_size, aux_data_buffer_,
                                  error)) {
          return !error;
        }
        if (!etm_decoder_) {
          LOG(ERROR) << "ETMDecoder isn't created";
          return false;
        }
        return etm_decoder_->ProcessData(aux_data_buffer_.data(), aux_size, !aux.Unformatted(),
                                         aux.Cpu());
      }
    } else if (r.type() == PERF_RECORD_MMAP && r.InKernel()) {
      auto& mmap_r = static_cast<MmapRecord&>(r);
      if (android::base::StartsWith(mmap_r.filename, DEFAULT_KERNEL_MMAP_NAME)) {
        kernel_map_start_addr_ = mmap_r.data->addr;
      }
    }
    return true;
  }

  bool PostProcess() override {
    if (etm_decoder_ && !etm_decoder_->FinishData()) {
      return false;
    }
    if (autofdo_callback_) {
      ProcessAutoFDOBinaryInfo();
    } else if (etm_binary_callback_) {
      ProcessETMBinary();
    }
    return true;
  }

  bool ProcessETMBranchListFeature() {
    if (autofdo_callback_) {
      LOG(ERROR) << "convert to autofdo format isn't support on perf.data with etm branch list";
      return false;
    }
    CHECK(etm_binary_callback_);
    std::string s;
    if (!reader_->ReadFeatureSection(PerfFileFormat::FEAT_ETM_BRANCH_LIST, &s)) {
      return false;
    }
    NativeBranchProfile profile;
    if (!StringToNativeBranchProfile(s, profile)) {
      return false;
    }
    for (auto& [key, binary] : profile.etm_data) {
      if (!binary_filter_.Filter(key.path)) {
        continue;
      }
      etm_binary_callback_(key, binary, profile.addr_type);
    }
    return true;
  }

  void ProcessInstrRange(const ETMInstrRange& instr_range) {
    if (!binary_filter_.Filter(instr_range.dso)) {
      return;
    }

    autofdo_binary_map_[instr_range.dso].AddInstrRange(instr_range);
  }

  void ProcessETMBranchList(const ETMBranchList& branch_list) {
    if (!binary_filter_.Filter(branch_list.dso)) {
      return;
    }

    auto& binary = etm_binary_map_[branch_list.dso];
    auto& branch_map = binary.branch_map;
    ++branch_map[branch_list.addr][binary.GetBranch(branch_list.branch)];
  }

  void ProcessETMBinary() {
    for (auto& p : etm_binary_map_) {
      Dso* dso = p.first;
      ETMBinary& binary = p.second;
      binary.dso_type = dso->type();
      if (binary.dso_type == DSO_KERNEL && dso->GetDebugFilePath() == dso->Path()) {
        // vmlinux isn't available. We still use kernel ip addr. Put kernel start addr in proto
        // for address conversion later.
        binary_key_builder_.SetKernelStartAddr(kernel_map_start_addr_);
      }
      BinaryKey key = binary_key_builder_.Build(dso);
      etm_binary_callback_(key, binary, AddrType::FILE_OFFSET);
    }
  }

  ETMDumpOption etm_dump_option_;
  ETMThreadTreeWithFilter etm_thread_tree_;
  std::vector<uint8_t> aux_data_buffer_;
  std::unique_ptr<ETMDecoder> etm_decoder_;
  uint64_t kernel_map_start_addr_ = 0;
  // Store etm branch list data.
  std::unordered_map<Dso*, ETMBinary> etm_binary_map_;
};

class LBRPerfDataReader : public PerfDataReader {
 public:
  LBRPerfDataReader(std::unique_ptr<RecordFileReader> reader, const RegEx* binary_name_regex)
      : PerfDataReader(std::move(reader), binary_name_regex) {}

 private:
  bool ProcessRecord(Record& r) override {
    thread_tree_.Update(r);
    if (r.type() == PERF_RECORD_SAMPLE) {
      auto& sr = static_cast<SampleRecord&>(r);
      ThreadEntry* thread = thread_tree_.FindThread(sr.tid_data.tid);
      if (thread == nullptr || process_filter_.ShouldExcludePid(thread->pid)) {
        return true;
      }
      auto& stack = sr.branch_stack_data;
      lbr_data_.samples.resize(lbr_data_.samples.size() + 1);
      LBRSample& sample = lbr_data_.samples.back();
      std::pair<uint32_t, uint64_t> binary_addr = IpToBinaryAddr(*thread, sr.ip_data.ip);
      sample.binary_id = binary_addr.first;
      bool has_valid_binary_id = sample.binary_id != 0;
      sample.addr_in_file = binary_addr.second;
      sample.branches.resize(stack.stack_nr);
      for (size_t i = 0; i < stack.stack_nr; ++i) {
        uint64_t from_ip = stack.stack[i].from;
        uint64_t to_ip = stack.stack[i].to;
        LBRBranch& branch = sample.branches[i];
        binary_addr = IpToBinaryAddr(*thread, from_ip);
        branch.from_binary_id = binary_addr.first;
        branch.from_addr_in_file = binary_addr.second;
        binary_addr = IpToBinaryAddr(*thread, to_ip);
        branch.to_binary_id = binary_addr.first;
        branch.to_addr_in_file = binary_addr.second;
        if (branch.from_binary_id != 0 || branch.to_binary_id != 0) {
          has_valid_binary_id = true;
        }
      }
      if (!has_valid_binary_id) {
        lbr_data_.samples.pop_back();
      }
    }
    return true;
  }

  bool PostProcess() override {
    if (autofdo_callback_) {
      std::vector<Dso*> dsos(lbr_data_.binaries.size(), nullptr);
      for (const auto& [dso, binary_id] : dso_map_) {
        dsos[binary_id - 1] = dso;
      }
      BranchListToAutoFDOConverter converter;
      std::optional<std::vector<AutoFDOBinaryInfo>> binaries =
          converter.Convert(lbr_data_, dsos, AddrType::FILE_OFFSET);
      if (!binaries) {
        return false;
      }
      for (const auto& [dso, binary_id] : dso_map_) {
        autofdo_binary_map_[dso] = std::move(binaries.value()[binary_id - 1]);
      }
      ProcessAutoFDOBinaryInfo();
    } else if (lbr_data_callback_) {
      lbr_data_callback_(lbr_data_, AddrType::FILE_OFFSET);
    }
    return true;
  }

  std::pair<uint32_t, uint64_t> IpToBinaryAddr(ThreadEntry& thread, uint64_t ip) {
    const MapEntry* map = thread_tree_.FindMap(&thread, ip);
    Dso* dso = map->dso;
    if (thread_tree_.IsUnknownDso(dso) || !binary_filter_.Filter(dso)) {
      return std::make_pair(0, 0);
    }
    uint32_t binary_id = GetBinaryId(dso);
    uint64_t addr;
    auto offset = dso->IpToFileOffset(ip, map->start_addr, map->pgoff);
    if (offset) {
      addr = offset.value();
    } else if (dso->type() == DSO_KERNEL || dso->type() == DSO_KERNEL_MODULE) {
      // If we can't convert kernel/module IP to file offset (e.g. because vmlinux or kernel
      // module files are not available at this moment), we use raw IP address. They will be
      // converted during injection when vmlinux and kernel module files are available.
      addr = ip;
    } else {
      addr = 0;
    }
    return std::make_pair(binary_id, addr);
  }

  uint32_t GetBinaryId(Dso* dso) {
    if (auto it = dso_map_.find(dso); it != dso_map_.end()) {
      return it->second;
    }
    lbr_data_.binaries.push_back(binary_key_builder_.Build(dso));
    uint32_t binary_id = static_cast<uint32_t>(lbr_data_.binaries.size());
    dso_map_[dso] = binary_id;
    return binary_id;
  }

  LBRData lbr_data_;
  // Map from dso to binary_id in lbr_data_.
  std::unordered_map<Dso*, uint32_t> dso_map_;
};

// Read a protobuf file specified by branch_list.proto.
class BranchListReader {
 public:
  BranchListReader(std::string_view filename, const RegEx* binary_name_regex)
      : filename_(filename), binary_filter_(binary_name_regex) {}

  void AddCallback(const ETMBinaryCallback& callback) { etm_binary_callback_ = callback; }
  void AddCallback(const LBRDataCallback& callback) { lbr_data_callback_ = callback; }

  bool Read() {
    auto reader = BranchListProtoReader::CreateForFile(filename_);
    if (!reader) {
      return false;
    }
    NativeBranchProfile profile;
    if (!reader->Read(profile)) {
      return false;
    }
    if (etm_binary_callback_ && !profile.etm_data.empty()) {
      ProcessETMData(profile.etm_data, profile.addr_type);
    }
    if (lbr_data_callback_ && !profile.lbr_data.samples.empty()) {
      ProcessLBRData(profile.lbr_data, profile.addr_type);
    }
    return true;
  }

 private:
  void ProcessETMData(ETMBinaryMap& etm_data, AddrType addr_type) {
    for (auto& [key, binary] : etm_data) {
      if (!binary_filter_.Filter(key.path)) {
        continue;
      }
      etm_binary_callback_(key, binary, addr_type);
    }
  }

  void ProcessLBRData(LBRData& lbr_data, AddrType addr_type) {
    // 1. Check if we need to remove binaries.
    std::vector<uint32_t> new_ids(lbr_data.binaries.size());
    uint32_t next_id = 1;

    for (size_t i = 0; i < lbr_data.binaries.size(); ++i) {
      if (!binary_filter_.Filter(lbr_data.binaries[i].path)) {
        new_ids[i] = 0;
      } else {
        new_ids[i] = next_id++;
      }
    }

    if (next_id <= lbr_data.binaries.size()) {
      // 2. Modify lbr_data.binaries.
      for (size_t i = 0; i < lbr_data.binaries.size(); ++i) {
        if (new_ids[i] != 0) {
          size_t new_pos = new_ids[i] - 1;
          lbr_data.binaries[new_pos] = lbr_data.binaries[i];
        }
      }
      lbr_data.binaries.resize(next_id - 1);

      // 3. Modify lbr_data.samples.
      auto convert_id = [&](uint32_t& binary_id) {
        if (binary_id != 0) {
          binary_id = (binary_id <= new_ids.size()) ? new_ids[binary_id - 1] : 0;
        }
      };
      std::vector<LBRSample> new_samples;
      for (LBRSample& sample : lbr_data.samples) {
        convert_id(sample.binary_id);
        bool has_valid_binary_id = sample.binary_id != 0;
        for (LBRBranch& branch : sample.branches) {
          convert_id(branch.from_binary_id);
          convert_id(branch.to_binary_id);
          if (branch.from_binary_id != 0 || branch.to_binary_id != 0) {
            has_valid_binary_id = true;
          }
        }
        if (has_valid_binary_id) {
          new_samples.emplace_back(std::move(sample));
        }
      }
      lbr_data.samples = std::move(new_samples);
    }
    lbr_data_callback_(lbr_data, addr_type);
  }

  const std::string filename_;
  BinaryFilter binary_filter_;
  ETMBinaryCallback etm_binary_callback_;
  LBRDataCallback lbr_data_callback_;
};

// Write instruction ranges to a file in AutoFDO text format.
class AutoFDOWriter {
 public:
  void AddAutoFDOBinary(const BinaryKey& key, AutoFDOBinaryInfo& binary) {
    auto it = binary_map_.find(key);
    if (it == binary_map_.end()) {
      binary_map_[key] = std::move(binary);
    } else {
      it->second.Merge(binary);
    }
  }

  bool WriteAutoFDO(const std::string& output_filename) {
    std::unique_ptr<FILE, decltype(&fclose)> output_fp(fopen(output_filename.c_str(), "w"), fclose);
    if (!output_fp) {
      PLOG(ERROR) << "failed to write to " << output_filename;
      return false;
    }
    // autofdo_binary_map is used to store instruction ranges, which can have a large amount. And
    // it has a larger access time (instruction ranges * executed time). So it's better to use
    // unorder_maps to speed up access time. But we also want a stable output here, to compare
    // output changes result from code changes. So generate a sorted output here.
    std::vector<BinaryKey> keys;
    for (auto& p : binary_map_) {
      keys.emplace_back(p.first);
    }
    std::sort(keys.begin(), keys.end(),
              [](const BinaryKey& key1, const BinaryKey& key2) { return key1.path < key2.path; });
    if (keys.size() > 1) {
      std::println(output_fp.get(),
                   "// Please split this file. AutoFDO only accepts profile for one binary.");
    }
    for (const auto& key : keys) {
      const AutoFDOBinaryInfo& binary = binary_map_[key];
      // AutoFDO text format needs file_offsets instead of virtual addrs in a binary. So convert
      // vaddrs to file offsets.

      // Write range_count_map. Sort the output by addrs.
      std::vector<std::pair<AddrPair, uint64_t>> range_counts;
      for (std::pair<AddrPair, uint64_t> p : binary.range_count_map) {
        std::optional<uint64_t> start_offset = binary.VaddrToOffset(p.first.first);
        std::optional<uint64_t> end_offset = binary.VaddrToOffset(p.first.second);
        if (start_offset && end_offset) {
          p.first.first = start_offset.value();
          p.first.second = end_offset.value();
          range_counts.emplace_back(p);
        }
      }
      std::sort(range_counts.begin(), range_counts.end());
      std::println(output_fp.get(), "{}", range_counts.size());
      for (const auto& p : range_counts) {
        std::println(output_fp.get(), "{:x}-{:x}:{}", p.first.first, p.first.second, p.second);
      }

      // Write addr_count_map. Sort the output by addrs.
      std::vector<std::pair<uint64_t, uint64_t>> address_counts;
      for (std::pair<uint64_t, uint64_t> p : binary.address_count_map) {
        std::optional<uint64_t> offset = binary.VaddrToOffset(p.first);
        if (offset) {
          p.first = offset.value();
          address_counts.emplace_back(p);
        }
      }
      std::sort(address_counts.begin(), address_counts.end());
      std::println(output_fp.get(), "{}", address_counts.size());
      for (const auto& p : address_counts) {
        std::println(output_fp.get(), "{:x}:{}", p.first, p.second);
      }

      // Write branch_count_map. Sort the output by addrs.
      std::vector<std::pair<AddrPair, uint64_t>> branch_counts;
      for (std::pair<AddrPair, uint64_t> p : binary.branch_count_map) {
        std::optional<uint64_t> from_offset = binary.VaddrToOffset(p.first.first);
        std::optional<uint64_t> to_offset = binary.VaddrToOffset(p.first.second);
        if (from_offset) {
          p.first.first = from_offset.value();
          p.first.second = to_offset ? to_offset.value() : 0;
          branch_counts.emplace_back(p);
        }
      }
      std::sort(branch_counts.begin(), branch_counts.end());
      std::println(output_fp.get(), "{}", branch_counts.size());
      for (const auto& p : branch_counts) {
        std::println(output_fp.get(), "{:x}->{:x}:{}", p.first.first, p.first.second, p.second);
      }

      // Write the binary path in comment.
      std::println(output_fp.get(), "// build_id: {}", key.build_id.ToString());
      std::println(output_fp.get(), "// {}\n", key.path);
    }
    return true;
  }

  // Write bolt profile in format documented in
  // https://github.com/llvm/llvm-project/blob/main/bolt/include/bolt/Profile/DataAggregator.h#L372.
  bool WriteBolt(const std::string& output_filename) {
    std::unique_ptr<FILE, decltype(&fclose)> output_fp(fopen(output_filename.c_str(), "w"), fclose);
    if (!output_fp) {
      PLOG(ERROR) << "failed to write to " << output_filename;
      return false;
    }
    // autofdo_binary_map is used to store instruction ranges, which can have a large amount. And
    // it has a larger access time (instruction ranges * executed time). So it's better to use
    // unorder_maps to speed up access time. But we also want a stable output here, to compare
    // output changes result from code changes. So generate a sorted output here.
    std::vector<BinaryKey> keys;
    for (auto& p : binary_map_) {
      keys.emplace_back(p.first);
    }
    std::sort(keys.begin(), keys.end(),
              [](const BinaryKey& key1, const BinaryKey& key2) { return key1.path < key2.path; });
    if (keys.size() > 1) {
      std::println(output_fp.get(),
                   "// Please split this file. BOLT only accepts profile for one binary.");
    }

    for (const auto& key : keys) {
      const AutoFDOBinaryInfo& binary = binary_map_[key];
      // Write range_count_map. Sort the output by addrs.
      std::vector<std::pair<AddrPair, uint64_t>> range_counts;
      for (const auto& p : binary.range_count_map) {
        range_counts.emplace_back(p);
      }
      std::sort(range_counts.begin(), range_counts.end());
      for (const auto& p : range_counts) {
        std::println(output_fp.get(), "F {:x} {:x} {}", p.first.first, p.first.second, p.second);
      }

      // Write branch_count_map. Sort the output by addrs.
      std::vector<std::pair<AddrPair, uint64_t>> branch_counts;
      for (const auto& p : binary.branch_count_map) {
        branch_counts.emplace_back(p);
      }
      std::sort(branch_counts.begin(), branch_counts.end());
      for (const auto& p : branch_counts) {
        std::println(output_fp.get(), "B {:x} {:x} {} 0", p.first.first, p.first.second, p.second);
      }

      // Write the binary path in comment.
      std::println(output_fp.get(), "// build_id: {}", key.build_id.ToString());
      std::println(output_fp.get(), "// {}", key.path);
    }
    return true;
  }

 private:
  std::unordered_map<BinaryKey, AutoFDOBinaryInfo, BinaryKeyHash> binary_map_;
};

// Merge branch list data.
class BranchListMerger {
 public:
  BranchListMerger() : file_count_(0) {}

  bool AddETMBinary(const BinaryKey& key, ETMBinary& binary, AddrType addr_type) {
    if (!UpdateAddrType(addr_type)) {
      return false;
    }
    if (auto it = etm_data_.find(key); it != etm_data_.end()) {
      it->second.Merge(binary);
    } else {
      etm_data_[key] = std::move(binary);
    }
    return true;
  }

  bool AddLBRData(LBRData& lbr_data, AddrType addr_type) {
    if (!UpdateAddrType(addr_type)) {
      return false;
    }
    // 1. Merge binaries.
    std::vector<uint32_t> new_ids(lbr_data.binaries.size());
    for (size_t i = 0; i < lbr_data.binaries.size(); i++) {
      const BinaryKey& key = lbr_data.binaries[i];
      if (auto it = lbr_binary_id_map_.find(key); it != lbr_binary_id_map_.end()) {
        new_ids[i] = it->second;
      } else {
        uint32_t next_id = static_cast<uint32_t>(lbr_binary_id_map_.size()) + 1;
        new_ids[i] = next_id;
        lbr_binary_id_map_[key] = next_id;
        lbr_data_.binaries.emplace_back(key);
      }
    }

    // 2. Merge samples.
    auto convert_id = [&](uint32_t& binary_id) {
      if (binary_id != 0) {
        binary_id = (binary_id <= new_ids.size()) ? new_ids[binary_id - 1] : 0;
      }
    };

    for (LBRSample& sample : lbr_data.samples) {
      convert_id(sample.binary_id);
      for (LBRBranch& branch : sample.branches) {
        convert_id(branch.from_binary_id);
        convert_id(branch.to_binary_id);
      }
      lbr_data_.samples.emplace_back(std::move(sample));
    }
    return true;
  }

  bool Merge(BranchListMerger& other) {
    if (other.addr_type_.has_value()) {
      if (!other.GetETMData().empty()) {
        for (auto& p : other.GetETMData()) {
          if (!AddETMBinary(p.first, p.second, other.addr_type_.value())) {
            return false;
          }
        }
      }
      if (!other.GetLBRData().samples.empty()) {
        if (!AddLBRData(other.GetLBRData(), other.addr_type_.value())) {
          return false;
        }
      }
    }
    file_count_ += other.file_count_;
    return true;
  }

  ETMBinaryMap& GetETMData() { return etm_data_; }
  LBRData& GetLBRData() { return lbr_data_; }
  std::optional<AddrType> GetAddrType() const { return addr_type_; }

  void IncrementFileCount(size_t count) { file_count_ += count; }
  size_t GetFileCount() const { return file_count_; }

 private:
  bool UpdateAddrType(AddrType addr_type) {
    if (!addr_type_.has_value()) {
      addr_type_ = addr_type;
    } else if (addr_type_.value() != addr_type) {
      LOG(ERROR) << "Merging data with different address types: "
                 << static_cast<int>(addr_type_.value()) << " vs " << static_cast<int>(addr_type);
      return false;
    }
    return true;
  }

  std::optional<AddrType> addr_type_;
  ETMBinaryMap etm_data_;
  LBRData lbr_data_;
  std::unordered_map<BinaryKey, uint32_t, BinaryKeyHash> lbr_binary_id_map_;
  size_t file_count_;
};

// Read multiple branch list files and merge them using BranchListMerger.
// Read multiple branch list files and merge them using BranchListMerger.
class BranchListMergedReader {
 public:
  BranchListMergedReader(bool allow_mismatched_build_id, const RegEx* binary_name_regex,
                         size_t jobs)
      : allow_mismatched_build_id_(allow_mismatched_build_id),
        binary_name_regex_(binary_name_regex),
        jobs_(jobs),
        failed_to_read_count_(0),
        failed_to_merge_count_(0) {}

  std::unique_ptr<BranchListMerger> Read(const std::vector<std::string>& input_filenames) {
    std::mutex input_file_mutex;
    size_t input_file_index = 0;
    auto get_input_file = [&]() -> std::string_view {
      std::lock_guard<std::mutex> guard(input_file_mutex);
      if (input_file_index == input_filenames.size()) {
        return "";
      }
      if ((input_file_index + 1) % 100 == 0) {
        LOG(VERBOSE) << "Read input file " << (input_file_index + 1) << "/"
                     << input_filenames.size();
      }
      return input_filenames[input_file_index++];
    };

    failed_to_read_count_ = 0;
    failed_to_merge_count_ = 0;
    size_t thread_count = std::min(jobs_, input_filenames.size()) - 1;
    std::vector<BranchListMerger> thread_mergers(thread_count);
    std::vector<std::unique_ptr<std::thread>> threads;

    for (size_t i = 0; i < thread_count; i++) {
      threads.emplace_back(
          new std::thread([&, i]() { ReadInThreadFunction(get_input_file, thread_mergers[i]); }));
    }
    auto merger = std::make_unique<BranchListMerger>();
    ReadInThreadFunction(get_input_file, *merger);
    for (size_t i = 0; i < thread_count; i++) {
      threads[i]->join();
      if (!merger->Merge(thread_mergers[i])) {
        failed_to_merge_count_ += thread_mergers[i].GetFileCount();
      }
    }

    size_t total_files = input_filenames.size();
    size_t failed_read = failed_to_read_count_.load();
    size_t failed_merge = failed_to_merge_count_.load();
    size_t success_count = merger->GetFileCount();

    if (failed_read > 0 || failed_merge > 0) {
      LOG(WARNING) << "Branch list merge summary: total " << total_files << ", successfully merged "
                   << success_count << ", failed to read " << failed_read << ", failed to merge "
                   << failed_merge;
    }

    if (success_count == 0) {
      LOG(ERROR) << "No successfully merged files";
      return nullptr;
    }
    return merger;
  }

 private:
  void ReadInThreadFunction(const std::function<std::string_view()>& get_input_file,
                            BranchListMerger& merger) {
    while (true) {
      std::string_view input_file = get_input_file();
      if (input_file.empty()) {
        break;
      }
      bool merge_success = true;

      auto etm_callback = [&](const BinaryKey& key, ETMBinary& binary, AddrType addr_type) {
        if (!merge_success) {
          return;
        }
        BinaryKey new_key = key;
        if (allow_mismatched_build_id_) {
          new_key.build_id = BuildId();
        }
        if (binary.dso_type == DsoType::DSO_KERNEL) {
          ModifyBranchMapForKernel(new_key, binary, addr_type);
        }
        if (!merger.AddETMBinary(new_key, binary, addr_type)) {
          merge_success = false;
        }
      };
      auto lbr_callback = [&](LBRData& lbr_data, AddrType addr_type) {
        if (!merge_success) {
          return;
        }
        if (allow_mismatched_build_id_) {
          for (BinaryKey& key : lbr_data.binaries) {
            key.build_id = BuildId();
          }
        }
        if (!merger.AddLBRData(lbr_data, addr_type)) {
          merge_success = false;
        }
      };

      BranchListReader reader(input_file, binary_name_regex_);
      reader.AddCallback(etm_callback);
      reader.AddCallback(lbr_callback);
      if (!reader.Read()) {
        failed_to_read_count_++;
        continue;
      }
      if (merge_success) {
        merger.IncrementFileCount(1);
      } else {
        failed_to_merge_count_++;
      }
    }
  }

  void ModifyBranchMapForKernel(BinaryKey& key, ETMBinary& binary, AddrType addr_type) {
    if (key.type != BinaryType::KERNEL || key.kernel_info.kernel_start_addr == 0) {
      // vmlinux has been provided when generating branch lists. Addresses in branch lists are
      // already vaddrs in vmlinux.
      return;
    }
    {
      std::lock_guard<std::mutex> guard(kernel_dso_mutex_);
      if (!kernel_dso_) {
        BuildId build_id = key.build_id;
        kernel_dso_ = Dso::CreateDsoWithBuildId(binary.dso_type, key.path, build_id);
        if (!kernel_dso_) {
          return;
        }
        // Call IpToVaddrInFile once to initialize kernel start addr from vmlinux.
        kernel_dso_->IpToVaddrInFile(0, key.kernel_info.kernel_start_addr, 0);
      }
    }
    // Addresses are still kernel ip addrs in memory. Need to convert them to vaddrs in vmlinux.
    UnorderedETMBranchMap new_branch_map;
    for (auto& p : binary.branch_map) {
      uint64_t converted_addr;
      if (addr_type == AddrType::FILE_OFFSET) {
        auto offset = kernel_dso_->IpToFileOffset(p.first, key.kernel_info.kernel_start_addr, 0);
        converted_addr = offset.value_or(p.first);
      } else {
        converted_addr =
            kernel_dso_->IpToVaddrInFile(p.first, key.kernel_info.kernel_start_addr, 0);
      }
      new_branch_map[converted_addr] = std::move(p.second);
    }
    binary.branch_map = std::move(new_branch_map);
    key.kernel_info.kernel_start_addr = 0;
  }

  const bool allow_mismatched_build_id_;
  const RegEx* binary_name_regex_;
  size_t jobs_;
  std::unique_ptr<Dso> kernel_dso_;
  std::mutex kernel_dso_mutex_;
  std::atomic_size_t failed_to_read_count_;
  std::atomic_size_t failed_to_merge_count_;
};

// Write branch lists to a protobuf file specified by branch_list.proto.
static bool WriteBranchListFile(const std::string& output_filename, ETMBinaryMap&& etm_data,
                                LBRData&& lbr_data, AddrType addr_type, bool compress) {
  auto writer = BranchListProtoWriter::CreateForFile(output_filename, compress);
  if (!writer) {
    return false;
  }
  if (!etm_data.empty()) {
    return writer->Write(NativeBranchProfile::FromETMBinaryMap(std::move(etm_data), addr_type));
  }
  if (!lbr_data.samples.empty()) {
    return writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_data), addr_type));
  }
  // Don't produce empty output file.
  LOG(INFO) << "Skip empty output file.";
  unlink(output_filename.c_str());
  return true;
}

class InjectCommand : public Command {
 public:
  InjectCommand()
      : Command("inject", "parse etm instruction tracing data",
                // clang-format off
"Usage: simpleperf inject [options]\n"
"--binary binary_name         Generate data only for binaries matching binary_name regex.\n"
"-i file1,file2,...           Input files. Default is perf.data. Support below formats:\n"
"                               1. perf.data generated by recording cs-etm event type.\n"
"                               2. branch_list file generated by `inject --output branch-list`.\n"
"                             If a file name starts with @, it contains a list of input files.\n"
"-o <file>                    output file. Default is perf_inject.data.\n"
"--output <format>            Select output file format:\n"
"                               autofdo      -- text format accepted by TextSampleReader\n"
"                                               of AutoFDO\n"
"                               bolt         -- text format accepted by `perf2bolt --pa`\n"
"                               branch-list  -- protobuf file in etm_branch_list.proto\n"
"                             Default is autofdo.\n"
"--dump-etm type1,type2,...   Dump etm data. A type is one of raw, packet and element.\n"
"--exclude-perf               Exclude trace data for the recording process.\n"
"--exclude-process-name process_name_regex      Exclude data for processes with name containing\n"
"                                               the regular expression.\n"
#if defined(__ANDROID__)
"--only-profileable-app       Exclude trace data and binaries for non-profileable apps.\n"
#endif
"--symdir <dir>               Look for binaries in a directory recursively.\n"
"--add-version-code           Add version code in branch-list output.\n"
"--allow-mismatched-build-id  Allow mismatched build ids when searching for debug binaries.\n"
"-j <jobs>                    Use multiple threads to process branch list files.\n"
"-z                           Compress branch-list output\n"
"\n"
"Examples:\n"
"1. Generate autofdo text output.\n"
"$ simpleperf inject -i perf.data -o autofdo.txt --output autofdo\n"
"\n"
"2. Generate branch list proto, then convert to autofdo text.\n"
"$ simpleperf inject -i perf.data -o branch_list.data --output branch-list\n"
"$ simpleperf inject -i branch_list.data -o autofdo.txt --output autofdo\n"
                // clang-format on
        ) {
  }

  bool Run(const std::vector<std::string>& args) override {
    if (!ParseOptions(args)) {
      return false;
    }

    CHECK(!input_filenames_.empty());
    if (IsPerfDataFile(input_filenames_[0])) {
      switch (output_format_) {
        case OutputFormat::AutoFDO:
          [[fallthrough]];
        case OutputFormat::BOLT:
          return ConvertPerfDataToAutoFDO();
        case OutputFormat::BranchList:
          return ConvertPerfDataToBranchList();
      }
    } else {
      switch (output_format_) {
        case OutputFormat::AutoFDO:
          [[fallthrough]];
        case OutputFormat::BOLT:
          return ConvertBranchListToAutoFDO();
        case OutputFormat::BranchList:
          return ConvertBranchListToBranchList();
      }
    }
  }

 private:
  bool ParseOptions(const std::vector<std::string>& args) {
    const OptionFormatMap option_formats = {
        {"--add-version-code", {OptionValueType::NONE, OptionType::SINGLE}},
        {"--allow-mismatched-build-id", {OptionValueType::NONE, OptionType::SINGLE}},
        {"--binary", {OptionValueType::STRING, OptionType::SINGLE}},
        {"--dump-etm", {OptionValueType::STRING, OptionType::SINGLE}},
        {"--exclude-perf", {OptionValueType::NONE, OptionType::SINGLE}},
        {"--exclude-process-name", {OptionValueType::STRING, OptionType::MULTIPLE}},
        {"-i", {OptionValueType::STRING, OptionType::MULTIPLE}},
        {"-j", {OptionValueType::UINT, OptionType::SINGLE}},
        {"-o", {OptionValueType::STRING, OptionType::SINGLE}},
#if defined(__ANDROID__)
        {"--only-profileable-app", {OptionValueType::NONE, OptionType::SINGLE}},
#endif
        {"--output", {OptionValueType::STRING, OptionType::SINGLE}},
        {"--symdir", {OptionValueType::STRING, OptionType::MULTIPLE}},
        {"-z", {OptionValueType::NONE, OptionType::SINGLE}},
    };
    OptionValueMap options;
    std::vector<std::pair<OptionName, OptionValue>> ordered_options;
    if (!PreprocessOptions(args, option_formats, &options, &ordered_options, nullptr)) {
      return false;
    }

    add_version_code_ = options.PullBoolValue("--add-version-code");
    if (options.PullBoolValue("--allow-mismatched-build-id")) {
      allow_mismatched_build_id_ = true;
      Dso::AllowMismatchedBuildId();
    }
    if (auto value = options.PullValue("--binary"); value) {
      binary_name_regex_ = RegEx::Create(value->str_value);
      if (binary_name_regex_ == nullptr) {
        return false;
      }
    }
    if (auto value = options.PullValue("--dump-etm"); value) {
      if (!ParseEtmDumpOption(value->str_value, &etm_dump_option_)) {
        return false;
      }
    }
    exclude_perf_ = options.PullBoolValue("--exclude-perf");
    for (const std::string& value : options.PullStringValues("--exclude-process-name")) {
      std::unique_ptr<RegEx> regex = RegEx::Create(value);
      if (regex == nullptr) {
        return false;
      }
      exclude_process_names_.emplace_back(std::move(regex));
    }

    for (const OptionValue& value : options.PullValues("-i")) {
      std::vector<std::string> files = android::base::Split(value.str_value, ",");
      for (std::string& file : files) {
        if (android::base::StartsWith(file, "@")) {
          if (!ReadFileList(file.substr(1), &input_filenames_)) {
            return false;
          }
        } else {
          input_filenames_.emplace_back(file);
        }
      }
    }
    if (input_filenames_.empty()) {
      input_filenames_.emplace_back("perf.data");
    }
    if (!options.PullUintValue("-j", &jobs_, 1)) {
      return false;
    }
    options.PullStringValue("-o", &output_filename_);
#if defined(__ANDROID__)
    only_profileable_app_ = options.PullBoolValue("--only-profileable-app");
#endif
    if (auto value = options.PullValue("--output"); value) {
      const std::string& output = value->str_value;
      if (output == "autofdo") {
        output_format_ = OutputFormat::AutoFDO;
      } else if (output == "bolt") {
        output_format_ = OutputFormat::BOLT;
      } else if (output == "branch-list") {
        output_format_ = OutputFormat::BranchList;
      } else {
        LOG(ERROR) << "unknown format in --output option: " << output;
        return false;
      }
    }
    if (std::vector<OptionValue> values = options.PullValues("--symdir"); !values.empty()) {
      for (const OptionValue& value : values) {
        if (!Dso::AddSymbolDir(value.str_value)) {
          return false;
        }
      }
      // Symbol dirs are cleaned when Dso count is decreased to zero, which can happen between
      // processing input files. To make symbol dirs always available, create a placeholder dso to
      // prevent cleaning from happening.
      placeholder_dso_ = Dso::CreateDso(DSO_UNKNOWN_FILE, "unknown");
    }
    compress_ = options.PullBoolValue("-z");
    CHECK(options.values.empty());
    return true;
  }

  bool ReadFileList(const std::string& path, std::vector<std::string>* file_list) {
    std::string data;
    if (!android::base::ReadFileToString(path, &data)) {
      PLOG(ERROR) << "failed to read " << path;
      return false;
    }
    std::vector<std::string> tokens = android::base::Tokenize(data, " \t\n\r");
    file_list->insert(file_list->end(), tokens.begin(), tokens.end());
    return true;
  }

  bool ReadPerfDataFiles(const std::function<void(PerfDataReader&)> reader_callback) {
    if (input_filenames_.empty()) {
      return true;
    }

    std::string expected_data_type;
    for (const auto& filename : input_filenames_) {
      std::unique_ptr<RecordFileReader> file_reader = RecordFileReader::CreateInstance(filename);
      if (!file_reader) {
        return false;
      }
      std::string data_type = PerfDataReader::GetDataType(*file_reader);
      if (expected_data_type.empty()) {
        expected_data_type = data_type;
      } else if (expected_data_type != data_type) {
        LOG(ERROR) << "files have different data type: " << input_filenames_[0] << ", " << filename;
        return false;
      }
      std::unique_ptr<PerfDataReader> reader;
      if (data_type == "etm") {
        reader.reset(new ETMPerfDataReader(std::move(file_reader), binary_name_regex_.get(),
                                           etm_dump_option_));
      } else if (data_type == "lbr") {
        reader.reset(new LBRPerfDataReader(std::move(file_reader), binary_name_regex_.get()));
      } else {
        LOG(ERROR) << "unsupported data type " << data_type << " in " << filename;
        return false;
      }
      if (!reader->SetProcessFilter(exclude_perf_, exclude_process_names_, only_profileable_app_)) {
        return false;
      }
      reader_callback(*reader);
      if (!reader->Read()) {
        return false;
      }
    }
    return true;
  }

  bool ConvertPerfDataToAutoFDO() {
    AutoFDOWriter autofdo_writer;
    auto afdo_callback = [&](const BinaryKey& key, AutoFDOBinaryInfo& binary) {
      autofdo_writer.AddAutoFDOBinary(key, binary);
    };
    auto reader_callback = [&](PerfDataReader& reader) { reader.AddCallback(afdo_callback); };
    if (!ReadPerfDataFiles(reader_callback)) {
      return false;
    }
    if (output_format_ == OutputFormat::AutoFDO) {
      return autofdo_writer.WriteAutoFDO(output_filename_);
    }
    CHECK(output_format_ == OutputFormat::BOLT);
    return autofdo_writer.WriteBolt(output_filename_);
  }

  bool ConvertPerfDataToBranchList() {
    BranchListMerger merger;
    bool success = true;
    auto etm_callback = [&](const BinaryKey& key, ETMBinary& binary, AddrType addr_type) {
      if (!merger.AddETMBinary(key, binary, addr_type)) {
        success = false;
      }
    };
    auto lbr_callback = [&](LBRData& lbr_data, AddrType addr_type) {
      if (!merger.AddLBRData(lbr_data, addr_type)) {
        success = false;
      }
    };

    auto reader_callback = [&](PerfDataReader& reader) {
      if (add_version_code_) {
        reader.SetReadVersionCode(true);
      }
      reader.AddCallback(etm_callback);
      reader.AddCallback(lbr_callback);
    };
    if (!ReadPerfDataFiles(reader_callback) || !success) {
      return false;
    }
    AddrType addr_type = merger.GetAddrType().value_or(AddrType::FILE_OFFSET);
    return WriteBranchListFile(output_filename_, std::move(merger.GetETMData()),
                               std::move(merger.GetLBRData()), addr_type, compress_);
  }

  bool ConvertBranchListToAutoFDO() {
    Dso::AllowMissingExpectedBuildId();
    // Step1 : Merge branch lists from all input files.
    BranchListMergedReader reader(allow_mismatched_build_id_, binary_name_regex_.get(), jobs_);
    std::unique_ptr<BranchListMerger> merger = reader.Read(input_filenames_);
    if (!merger) {
      return false;
    }

    // Step2: Convert ETMBinary and LBRData to AutoFDOBinaryInfo.
    AutoFDOWriter autofdo_writer;
    BranchListToAutoFDOConverter converter;
    for (auto& p : merger->GetETMData()) {
      const BinaryKey& key = p.first;
      ETMBinary& binary = p.second;
      std::unique_ptr<AutoFDOBinaryInfo> autofdo_binary =
          converter.Convert(key, binary, merger->GetAddrType().value_or(AddrType::FILE_OFFSET));
      if (autofdo_binary) {
        // Create new BinaryKey with kernel_start_addr = 0. Because AutoFDO output doesn't care
        // kernel_start_addr.
        BinaryKey afdo_key = key;
        if (afdo_key.type == BinaryType::KERNEL) {
          afdo_key.kernel_info.kernel_start_addr = 0;
        }
        autofdo_writer.AddAutoFDOBinary(afdo_key, *autofdo_binary);
      }
    }
    if (!merger->GetLBRData().samples.empty()) {
      LBRData& lbr_data = merger->GetLBRData();
      AddrType addr_type = merger->GetAddrType().value_or(AddrType::FILE_OFFSET);

      std::vector<Dso*> dsos(lbr_data.binaries.size(), nullptr);
      std::vector<std::unique_ptr<Dso>> dso_holders(lbr_data.binaries.size());
      for (size_t i = 0; i < lbr_data.binaries.size(); ++i) {
        dso_holders[i] = BranchListToAutoFDOConverter::CreateDso(lbr_data.binaries[i],
                                                                 lbr_data.binaries[i].GetDsoType());
        if (dso_holders[i]) {
          dsos[i] = dso_holders[i].get();
        }
      }

      std::optional<std::vector<AutoFDOBinaryInfo>> binaries =
          converter.Convert(lbr_data, dsos, addr_type);
      if (!binaries) {
        return false;
      }
      for (size_t i = 0; i < binaries.value().size(); ++i) {
        BinaryKey& key = lbr_data.binaries[i];
        AutoFDOBinaryInfo& binary = binaries.value()[i];
        Dso* dso = dsos[i];
        if (!dso) {
          continue;
        }
        binary.GetExecutableSegments(dso);
        autofdo_writer.AddAutoFDOBinary(key, binary);
      }
    }

    // Step3: Write AutoFDOBinaryInfo.
    if (output_format_ == OutputFormat::AutoFDO) {
      return autofdo_writer.WriteAutoFDO(output_filename_);
    }
    CHECK(output_format_ == OutputFormat::BOLT);
    return autofdo_writer.WriteBolt(output_filename_);
  }

  bool ConvertBranchListToBranchList() {
    // Step1 : Merge branch lists from all input files.
    BranchListMergedReader reader(allow_mismatched_build_id_, binary_name_regex_.get(), jobs_);
    std::unique_ptr<BranchListMerger> merger = reader.Read(input_filenames_);
    if (!merger) {
      return false;
    }
    // Step2: Write ETMBinary.
    AddrType addr_type = merger->GetAddrType().value_or(AddrType::FILE_OFFSET);
    return WriteBranchListFile(output_filename_, std::move(merger->GetETMData()),
                               std::move(merger->GetLBRData()), addr_type, compress_);
  }

  std::unique_ptr<RegEx> binary_name_regex_;
  bool exclude_perf_ = false;
  std::vector<std::unique_ptr<RegEx>> exclude_process_names_;
  bool only_profileable_app_ = false;
  std::vector<std::string> input_filenames_;
  std::string output_filename_ = "perf_inject.data";
  OutputFormat output_format_ = OutputFormat::AutoFDO;
  ETMDumpOption etm_dump_option_;
  bool compress_ = false;
  bool allow_mismatched_build_id_ = false;
  bool add_version_code_ = false;
  size_t jobs_ = 1;

  std::unique_ptr<Dso> placeholder_dso_;
};

}  // namespace

void RegisterInjectCommand() {
  RegisterCommand("inject", [] { return std::unique_ptr<Command>(new InjectCommand); });
}

}  // namespace simpleperf
