/*
 * Copyright (C) 2023 The Android Open Source Project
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

#include "BranchListFile.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

#include <android-base/file.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#if defined(__ANDROID__)
#include <android-base/properties.h>
#endif
#include "ETMDecoder.h"
#include "ZstdUtil.h"
#include "system/extras/simpleperf/branch_list.pb.h"
#include "system/extras/simpleperf/native_branch_profile.pb.h"
#include "utils/app_utils.h"
#include "utils/file_io_utils.h"
#include "utils/string_utils.h"

namespace simpleperf {

static constexpr std::string_view ETM_BRANCH_LIST_PROTO_MAGIC = "simpleperf:EtmBranchList";
// Two null terminators are included so the string view has size 28, matching
// the 28-byte magic field in the file header, as shown in native_branch_profile.proto.
static constexpr std::string_view NATIVE_BRANCH_PROFILE_PROTO_MAGIC{
    "AndroidNativeBranchProfile\0\0", 28};

std::string ETMBranchToProtoString(const std::vector<bool>& branch) {
  size_t bytes = (branch.size() + 7) / 8;
  std::string res(bytes, '\0');
  for (size_t i = 0; i < branch.size(); i++) {
    if (branch[i]) {
      res[i >> 3] |= 1 << (i & 7);
    }
  }
  return res;
}

std::vector<bool> ProtoStringToETMBranch(const std::string& s, size_t bit_size) {
  std::vector<bool> branch(bit_size, false);
  // Avoid out-of-bounds read when bit_size is larger than the bits available in string s.
  // s.size() * 8 is safe from overflow due to physical memory limits.
  size_t safe_bit_size = std::min(bit_size, s.size() * 8);
  for (size_t i = 0; i < safe_bit_size; i++) {
    if (s[i >> 3] & (1 << (i & 7))) {
      branch[i] = true;
    }
  }
  return branch;
}

static std::optional<proto::ETMBinary::BinaryType> ToProtoBinaryType(DsoType dso_type) {
  switch (dso_type) {
    case DSO_ELF_FILE:
      return proto::ETMBinary::ELF_FILE;
    case DSO_KERNEL:
      return proto::ETMBinary::KERNEL;
    case DSO_KERNEL_MODULE:
      return proto::ETMBinary::KERNEL_MODULE;
    default:
      LOG(ERROR) << "unexpected dso type " << dso_type;
      return std::nullopt;
  }
}

bool ETMBinaryMapToString(ETMBinaryMap&& binary_map, std::string& s, AddrType addr_type) {
  auto writer = BranchListProtoWriter::CreateForString(&s, false);
  if (!writer) {
    return false;
  }
  if (!writer->Write(NativeBranchProfile::FromETMBinaryMap(std::move(binary_map), addr_type))) {
    return false;
  }
  return true;
}

static std::optional<DsoType> ToDsoType(proto::ETMBinary::BinaryType binary_type) {
  switch (binary_type) {
    case proto::ETMBinary::ELF_FILE:
      return DSO_ELF_FILE;
    case proto::ETMBinary::KERNEL:
      return DSO_KERNEL;
    case proto::ETMBinary::KERNEL_MODULE:
      return DSO_KERNEL_MODULE;
    default:
      LOG(ERROR) << "unexpected binary type " << binary_type;
      return std::nullopt;
  }
}

static std::optional<AddrType> GetAddrType(proto::NativeBranchProfile::AddrType addr_type) {
  switch (addr_type) {
    case proto::NativeBranchProfile::FILE_VADDR:
      return AddrType::FILE_VADDR;
    case proto::NativeBranchProfile::FILE_OFFSET:
      return AddrType::FILE_OFFSET;
    default:
      return std::nullopt;
  }
}

bool StringToNativeBranchProfile(const std::string& s, NativeBranchProfile& profile) {
  auto reader = BranchListProtoReader::CreateForString(s);
  if (!reader) {
    return false;
  }
  return reader->Read(profile);
}

class ETMThreadTreeWhenRecording : public ETMThreadTree {
 public:
  ETMThreadTreeWhenRecording(bool dump_maps_from_proc)
      : dump_maps_from_proc_(dump_maps_from_proc) {}

  ThreadTree& GetThreadTree() { return thread_tree_; }
  void ExcludePid(pid_t pid) { exclude_pid_ = pid; }

  const ThreadEntry* FindThread(int tid) override {
    const ThreadEntry* thread = thread_tree_.FindThread(tid);
    if (thread == nullptr) {
      if (dump_maps_from_proc_) {
        thread = FindThreadFromProc(tid);
      }
      if (thread == nullptr) {
        return nullptr;
      }
    }
    if (exclude_pid_ && exclude_pid_ == thread->pid) {
      return nullptr;
    }

    if (dump_maps_from_proc_) {
      DumpMapsFromProc(thread->pid);
    }
    return thread;
  }

  void DisableThreadExitRecords() override { thread_tree_.DisableThreadExitRecords(); }
  const MapSet& GetKernelMaps() override { return thread_tree_.GetKernelMaps(); }

 private:
  const ThreadEntry* FindThreadFromProc(int tid) {
    std::string comm;
    pid_t pid;
    if (ReadThreadNameAndPid(tid, &comm, &pid)) {
      thread_tree_.SetThreadName(pid, tid, comm);
      return thread_tree_.FindThread(tid);
    }
    return nullptr;
  }

  void DumpMapsFromProc(int pid) {
    if (dumped_processes_.count(pid) == 0) {
      dumped_processes_.insert(pid);
      std::vector<ThreadMmap> maps;
      if (GetThreadMmapsInProcess(pid, &maps)) {
        for (const auto& map : maps) {
          thread_tree_.AddThreadMap(pid, pid, map.start_addr, map.len, map.pgoff, map.name);
        }
      }
    }
  }

  ThreadTree thread_tree_;
  bool dump_maps_from_proc_;
  std::unordered_set<int> dumped_processes_;
  std::optional<pid_t> exclude_pid_;
};

class ETMBranchListGeneratorImpl : public ETMBranchListGenerator {
 public:
  ETMBranchListGeneratorImpl(bool dump_maps_from_proc)
      : thread_tree_(dump_maps_from_proc), binary_filter_(nullptr) {}

  void SetExcludePid(pid_t pid) override { thread_tree_.ExcludePid(pid); }
  void SetBinaryFilter(const RegEx* binary_name_regex) override {
    binary_filter_.SetRegex(binary_name_regex);
  }

  bool ProcessRecord(const Record& r, bool& consumed) override;
  ETMBinaryMap GetETMBinaryMap() override;

 private:
  struct AuxRecordData {
    uint64_t start;
    uint64_t end;
    bool formatted;
    AuxRecordData(uint64_t start, uint64_t end, bool formatted)
        : start(start), end(end), formatted(formatted) {}
  };

  struct PerCpuData {
    std::vector<uint8_t> aux_data;
    uint64_t data_offset = 0;
    std::queue<AuxRecordData> aux_records;
  };

  bool ProcessAuxRecord(const AuxRecord& r);
  bool ProcessAuxTraceRecord(const AuxTraceRecord& r);
  void ProcessBranchList(const ETMBranchList& branch_list);

  ETMThreadTreeWhenRecording thread_tree_;
  uint64_t kernel_map_start_addr_ = 0;
  BinaryFilter binary_filter_;
  std::map<uint32_t, PerCpuData> cpu_map_;
  std::unique_ptr<ETMDecoder> etm_decoder_;
  std::unordered_map<Dso*, ETMBinary> branch_list_binary_map_;
};

bool ETMBranchListGeneratorImpl::ProcessRecord(const Record& r, bool& consumed) {
  consumed = true;  // No need to store any records.
  uint32_t type = r.type();
  if (type == PERF_RECORD_AUXTRACE_INFO) {
    etm_decoder_ = ETMDecoder::Create(*static_cast<const AuxTraceInfoRecord*>(&r), thread_tree_);
    if (!etm_decoder_) {
      return false;
    }
    etm_decoder_->RegisterCallback(
        [this](const ETMBranchList& branch) { ProcessBranchList(branch); });
    return true;
  }
  if (type == PERF_RECORD_AUX) {
    return ProcessAuxRecord(*static_cast<const AuxRecord*>(&r));
  }
  if (type == PERF_RECORD_AUXTRACE) {
    return ProcessAuxTraceRecord(*static_cast<const AuxTraceRecord*>(&r));
  }
  if (type == PERF_RECORD_MMAP && r.InKernel()) {
    auto& mmap_r = *static_cast<const MmapRecord*>(&r);
    if (android::base::StartsWith(mmap_r.filename, DEFAULT_KERNEL_MMAP_NAME)) {
      kernel_map_start_addr_ = mmap_r.data->addr;
    }
  }
  thread_tree_.GetThreadTree().Update(r);
  return true;
}

bool ETMBranchListGeneratorImpl::ProcessAuxRecord(const AuxRecord& r) {
  auto result = SafeAdd(r.data->aux_offset, r.data->aux_size);
  if (!result || r.data->aux_size > SIZE_MAX) {
    LOG(ERROR) << "invalid aux record";
    return false;
  }
  size_t size = r.data->aux_size;
  uint64_t start = r.data->aux_offset;
  uint64_t end = result.value();
  PerCpuData& data = cpu_map_[r.Cpu()];
  if (start >= data.data_offset && end <= data.data_offset + data.aux_data.size()) {
    // The ETM data is available. Process it now.
    uint8_t* p = data.aux_data.data() + (start - data.data_offset);
    if (!etm_decoder_) {
      LOG(ERROR) << "ETMDecoder isn't created";
      return false;
    }
    return etm_decoder_->ProcessData(p, size, !r.Unformatted(), r.Cpu());
  }
  // The ETM data isn't available. Put the aux record into queue.
  data.aux_records.emplace(start, end, !r.Unformatted());
  return true;
}

bool ETMBranchListGeneratorImpl::ProcessAuxTraceRecord(const AuxTraceRecord& r) {
  auto result = SafeAdd(r.data->offset, r.data->aux_size);
  if (!result || r.data->aux_size > SIZE_MAX) {
    LOG(ERROR) << "invalid auxtrace record";
    return false;
  }
  size_t size = r.data->aux_size;
  uint64_t start = r.data->offset;
  uint64_t end = result.value();
  PerCpuData& data = cpu_map_[r.Cpu()];
  data.data_offset = start;
  CHECK(r.location.addr != nullptr);
  data.aux_data.resize(size);
  memcpy(data.aux_data.data(), r.location.addr, size);

  // Process cached aux records.
  while (!data.aux_records.empty() && data.aux_records.front().start < end) {
    const AuxRecordData& aux = data.aux_records.front();
    if (aux.start >= start && aux.end <= end) {
      uint8_t* p = data.aux_data.data() + (aux.start - start);
      if (!etm_decoder_) {
        LOG(ERROR) << "ETMDecoder isn't created";
        return false;
      }
      if (!etm_decoder_->ProcessData(p, aux.end - aux.start, aux.formatted, r.Cpu())) {
        return false;
      }
    }
    data.aux_records.pop();
  }
  return true;
}

void ETMBranchListGeneratorImpl::ProcessBranchList(const ETMBranchList& branch_list) {
  if (!binary_filter_.Filter(branch_list.dso)) {
    return;
  }
  auto& binary = branch_list_binary_map_[branch_list.dso];
  auto& branch_map = binary.branch_map;
  ++branch_map[branch_list.addr][binary.GetBranch(branch_list.branch)];
}

ETMBinaryMap ETMBranchListGeneratorImpl::GetETMBinaryMap() {
  ETMBinaryMap binary_map;
  BinaryKeyBuilder key_builder;
  for (auto& p : branch_list_binary_map_) {
    Dso* dso = p.first;
    ETMBinary& binary = p.second;
    binary.dso_type = dso->type();
    if (binary.dso_type == DSO_KERNEL) {
      if (kernel_map_start_addr_ == 0) {
        LOG(WARNING) << "Can't convert kernel ip addresses without kernel start addr. So remove "
                        "branches for the kernel.";
        continue;
      }
      key_builder.SetKernelStartAddr(kernel_map_start_addr_);
    }
    BinaryKey key = key_builder.Build(dso);
    binary_map[key] = std::move(binary);
  }
  return binary_map;
}

std::unique_ptr<ETMBranchListGenerator> ETMBranchListGenerator::Create(bool dump_maps_from_proc) {
  return std::unique_ptr<ETMBranchListGenerator>(
      new ETMBranchListGeneratorImpl(dump_maps_from_proc));
}

ETMBranchListGenerator::~ETMBranchListGenerator() {}

NativeBranchProfile NativeBranchProfile::FromETMBinaryMap(ETMBinaryMap&& etm_data,
                                                          AddrType addr_type) {
  NativeBranchProfile profile;
  profile.source = TraceSource::ARM_ETE;
  profile.addr_type = addr_type;
  profile.etm_data = std::move(etm_data);
  return profile;
}

NativeBranchProfile NativeBranchProfile::FromLBRData(LBRData&& lbr_data, AddrType addr_type) {
  NativeBranchProfile profile;
  profile.source = TraceSource::LBR;
  profile.addr_type = addr_type;
  profile.lbr_data = std::move(lbr_data);
  return profile;
}

static const char* BinaryTypeToString(BinaryType type) {
  switch (type) {
    case BinaryType::APP:
      return "APP";
    case BinaryType::SYSTEM:
      return "SYSTEM";
    case BinaryType::KERNEL:
      return "KERNEL";
    case BinaryType::KERNEL_MODULE:
      return "KERNEL_MODULE";
  }
  return "UNKNOWN";
}

// Parses package name from app binary path. Examples:
// - /data/app/~~hash/com.example.app-hash/base.apk!/lib/arm64-v8a/libfoo.so -> "com.example.app"
// - /data/app/com.example.app-hash/base.apk -> "com.example.app"
// - /data/app/com.example.app/base.apk -> "com.example.app"
std::string BinaryKeyBuilder::GetPackageNameFromAppPath(std::string_view path) {
  if (!BinaryKey::IsAppBinary(path)) {
    return "";
  }
  // Constants from
  // frameworks/base/services/core/java/com/android/server/pm/PackageManagerService.java
  constexpr std::string_view kRandomDirPrefix = "~~";
  constexpr char kRandomCodepathPrefix = '-';
  std::string_view sub = path.substr(strlen(BinaryKey::kAppPathPrefix));
  if (sub.starts_with(kRandomDirPrefix)) {
    size_t slash_pos = sub.find('/');
    if (slash_pos == std::string_view::npos) {
      return "";
    }
    sub = sub.substr(slash_pos + 1);
  }
  size_t end_pos = sub.find_first_of("/!");
  std::string_view folder = (end_pos != std::string_view::npos) ? sub.substr(0, end_pos) : sub;
  if (folder.ends_with(".apk") || folder.ends_with(".vdex") || folder.ends_with(".odex")) {
    return "";
  }
  // Package names in Android are Java identifiers and cannot contain hyphens ('-').
  // PackageManagerService constructs code paths as /data/app/~~[randomA]/[pkg]-[randomB]/...
  // Thus, the first hyphen inside the folder name marks the end of the package name.
  size_t dash_pos = folder.find(kRandomCodepathPrefix);
  if (dash_pos != std::string_view::npos) {
    folder = folder.substr(0, dash_pos);
  }
  return std::string(folder);
}

// Parses ABI from app binary path. Examples:
// - /data/app/~~hash/com.example.app-hash/base.apk!/lib/arm64-v8a/libfoo.so -> "arm64-v8a"
// - /data/app/com.example.app/base.apk -> ""
std::string BinaryKeyBuilder::GetAbiFromAppPath(std::string_view path) {
  size_t lib_pos = path.rfind("/lib/");
  if (lib_pos == std::string_view::npos) {
    return "";
  }
  std::string_view sub_lib = path.substr(lib_pos + 5);
  size_t slash_pos = sub_lib.find('/');
  if (slash_pos == std::string_view::npos) {
    return "";
  }
  return std::string(sub_lib.substr(0, slash_pos));
}

// Parses APEX module name from APEX binary path. Examples:
// - /apex/com.android.runtime/bin/linker64 -> "com.android.runtime"
// - /apex/com.android.runtime@340000000/bin/linker64 -> "com.android.runtime"
std::string BinaryKeyBuilder::GetApexModuleNameFromApexPath(std::string_view path) {
  if (!BinaryKey::IsApexBinary(path)) {
    return "";
  }
  std::string_view sub = path.substr(strlen(BinaryKey::kApexPathPrefix));
  size_t slash_pos = sub.find('/');
  if (slash_pos != std::string_view::npos) {
    sub = sub.substr(0, slash_pos);
  }
  size_t at_pos = sub.find('@');
  if (at_pos != std::string_view::npos) {
    sub = sub.substr(0, at_pos);
  }
  return std::string(sub);
}

uint64_t BinaryKeyBuilder::GetApexVersionCode(const std::string& module_name) const {
  if (!apex_version_map_.has_value()) {
#if defined(__ANDROID__)
    apex_version_map_ = GetActiveApexModuleMap();
#else
    apex_version_map_ = std::unordered_map<std::string, uint64_t>();
#endif
  }
  auto it = apex_version_map_->find(module_name);
  return (it != apex_version_map_->end()) ? it->second : 0;
}

const std::unordered_map<std::string, AppInfo>& BinaryKeyBuilder::GetCachedAppInfoMap() const {
  if (!app_info_map_.has_value()) {
#if defined(__ANDROID__)
    app_info_map_ = GetAppInfoMap();
#else
    app_info_map_ = std::unordered_map<std::string, AppInfo>();
#endif
  }
  return app_info_map_.value();
}

uint64_t BinaryKeyBuilder::GetAppVersionCode(const std::string& package_name) const {
  const auto& map = GetCachedAppInfoMap();
  auto it = map.find(package_name);
  return (it != map.end()) ? it->second.version_code : 0;
}

bool BinaryKeyBuilder::IsProfileableAppUid([[maybe_unused]] uint32_t uid) const {
#if defined(__ANDROID__)
  auto opt_app_id = GetAppIdFromUid(uid);
  if (!opt_app_id.has_value()) {
    return false;
  }
  uint32_t app_id = opt_app_id.value();
  const auto& map = GetCachedAppInfoMap();
  if (!profileable_app_ids_.has_value()) {
    std::unordered_set<uint32_t> ids;
    for (const auto& [_, app_info] : map) {
      if (app_info.profileable) {
        ids.insert(app_info.app_id);
      }
    }
    profileable_app_ids_ = std::move(ids);
  }
  return profileable_app_ids_->count(app_id) > 0;
#else
  return false;
#endif
}

std::string BinaryKeyBuilder::GetSystemProperty(const std::string& key) const {
#if defined(__ANDROID__)
  return android::base::GetProperty(key, "");
#else
  (void)key;
  return "";
#endif
}

void BinaryKeyBuilder::ReadBuildIdFromFile(const Dso& dso, BuildId& build_id) const {
  GetBuildId(dso, build_id);
}

BinaryKey BinaryKeyBuilder::CreateKey(const Dso& dso, BinaryType type, bool read_build_id) const {
  BinaryKey key(dso.Path(), Dso::FindExpectedBuildIdForPath(dso.Path()), type);
  if (key.build_id.IsEmpty() && read_build_id) {
    ReadBuildIdFromFile(dso, key.build_id);
  }
  return key;
}

BinaryKey BinaryKeyBuilder::BuildKernelKey(Dso* dso) const {
  BinaryKey key = CreateKey(*dso, BinaryType::KERNEL);
  key.kernel_info.kernel_start_addr = kernel_start_addr_;
  return key;
}

BinaryKey BinaryKeyBuilder::BuildKernelModuleKey(Dso* dso) const {
  BinaryKey key = CreateKey(*dso, BinaryType::KERNEL_MODULE);
  KernelModuleDso* module_dso = static_cast<KernelModuleDso*>(dso);
  key.kernel_module_info.memory_start = module_dso->GetMemoryStart();
  key.kernel_module_info.memory_end = module_dso->GetMemoryEnd();
  const Symbol* symbol = module_dso->FindFirstSymbolInMemory();
  if (symbol != nullptr) {
    key.kernel_module_info.memory_symbol_name = symbol->Name();
    key.kernel_module_info.memory_symbol_addr = symbol->addr;
    key.kernel_module_info.memory_symbol_len = symbol->len;
  }
  return key;
}

BinaryKey BinaryKeyBuilder::BuildAppKey(Dso* dso) const {
  BinaryKey key = CreateKey(*dso, BinaryType::APP);
  if (BinaryKey::IsAppBinary(dso->Path())) {
    std::string package_name = GetPackageNameFromAppPath(dso->Path());
    if (!package_name.empty()) {
      key.app_info.package_name = package_name;
      if (read_version_code_) {
        key.app_info.version_code = GetAppVersionCode(package_name);
      }
    }
    std::string abi = GetAbiFromAppPath(dso->Path());
    if (!abi.empty()) {
      key.app_info.abi = abi;
    }
  }
  return key;
}

BinaryKey BinaryKeyBuilder::BuildSystemKey(Dso* dso) const {
  // We always want to get build id for apex binary, in case the fingerprint
  // and version code are not enough to locate the binary.
  BinaryKey key = CreateKey(*dso, BinaryType::SYSTEM,
                            require_build_id_ || BinaryKey::IsApexBinary(dso->Path()));
  if (!system_fingerprint_.has_value()) {
    system_fingerprint_ = GetSystemProperty("ro.build.fingerprint");
    vendor_fingerprint_ = GetSystemProperty("ro.vendor.build.fingerprint");
  }
  key.system_info.system_fingerprint = *system_fingerprint_;
  key.system_info.vendor_fingerprint = *vendor_fingerprint_;
  if (read_version_code_ && BinaryKey::IsApexBinary(dso->Path())) {
    std::string module_name = GetApexModuleNameFromApexPath(dso->Path());
    if (!module_name.empty()) {
      key.system_info.apex_info.module_name = module_name;
      key.system_info.apex_info.version_code = GetApexVersionCode(module_name);
    }
  }
  return key;
}

BinaryKey BinaryKeyBuilder::Build(Dso* dso) const {
  if (dso->type() == DSO_KERNEL) {
    return BuildKernelKey(dso);
  }
  if (dso->type() == DSO_KERNEL_MODULE) {
    return BuildKernelModuleKey(dso);
  }
  if (BinaryKey::IsAppBinary(dso->Path())) {
    return BuildAppKey(dso);
  }
  return BuildSystemKey(dso);
}

std::unique_ptr<BranchListProtoWriter> BranchListProtoWriter::CreateForFile(
    const std::string& output_filename, bool compress, size_t max_branches_per_message) {
  auto writer = std::unique_ptr<BranchListProtoWriter>(
      new BranchListProtoWriter(output_filename, nullptr, compress, max_branches_per_message));
  if (!writer->WriteHeader()) {
    return nullptr;
  }
  return writer;
}

std::unique_ptr<BranchListProtoWriter> BranchListProtoWriter::CreateForString(
    std::string* output_str, bool compress, size_t max_branches_per_message) {
  auto writer = std::unique_ptr<BranchListProtoWriter>(
      new BranchListProtoWriter("", output_str, compress, max_branches_per_message));
  if (!writer->WriteHeader()) {
    return nullptr;
  }
  return writer;
}

void BranchListProtoWriter::InitProfile(proto::NativeBranchProfile& profile, TraceSource source) {
  proto::NativeBranchProfile::TraceSource proto_source = proto::NativeBranchProfile::SOURCE_UNKNOWN;
  switch (source) {
    case TraceSource::ARM_ETE:
      proto_source = proto::NativeBranchProfile::SOURCE_ARM_ETE;
      break;
    case TraceSource::LBR:
      proto_source = proto::NativeBranchProfile::SOURCE_LBR;
      break;
    default:
      break;
  }
  profile.set_source(proto_source);
  proto::NativeBranchProfile::AddrType proto_addr_type = proto::NativeBranchProfile::FILE_VADDR;
  if (addr_type_ == AddrType::FILE_OFFSET) {
    proto_addr_type = proto::NativeBranchProfile::FILE_OFFSET;
  }
  profile.set_addr_type(proto_addr_type);
  auto* placeholder = profile.add_binaries();
  placeholder->set_path("unknown");
  binary_to_idx_.clear();
  binary_to_idx_[BinaryKey("unknown", BuildId())] = 0;
}

uint32_t BranchListProtoWriter::AddBinaryToProfile(proto::NativeBranchProfile& profile,
                                                   const BinaryKey& key) {
  uint32_t idx = profile.binaries_size();
  binary_to_idx_[key] = idx;
  auto* proto_binary = profile.add_binaries();
  proto_binary->set_path(key.path);
  if (!key.build_id.IsEmpty()) {
    proto_binary->set_build_id(key.build_id.ToString().substr(2));
  }
  switch (key.type) {
    case BinaryType::KERNEL:
      proto_binary->mutable_kernel()->set_kernel_start_addr(key.kernel_info.kernel_start_addr);
      break;
    case BinaryType::KERNEL_MODULE: {
      const auto& module_info = key.kernel_module_info;
      auto* proto_module = proto_binary->mutable_kernel_module();
      proto_module->set_memory_start(module_info.memory_start);
      proto_module->set_memory_end(module_info.memory_end);
      proto_module->set_memory_symbol_name(module_info.memory_symbol_name);
      proto_module->set_memory_symbol_addr(module_info.memory_symbol_addr);
      proto_module->set_memory_symbol_len(module_info.memory_symbol_len);
      break;
    }
    case BinaryType::APP: {
      auto* proto_app = proto_binary->mutable_app();
      if (!key.app_info.package_name.empty()) {
        proto_app->set_package_name(key.app_info.package_name);
      }
      if (key.app_info.version_code != 0) {
        proto_app->set_version_code(key.app_info.version_code);
      }
      if (!key.app_info.abi.empty()) {
        proto_app->set_abi(key.app_info.abi);
      }
      break;
    }
    case BinaryType::SYSTEM: {
      auto* proto_system = proto_binary->mutable_system();
      if (!key.system_info.apex_info.module_name.empty()) {
        auto* apex_info = proto_system->mutable_apex_info();
        apex_info->set_module_name(key.system_info.apex_info.module_name);
        apex_info->set_version_code(key.system_info.apex_info.version_code);
      }
      if (!key.system_info.system_fingerprint.empty()) {
        proto_system->set_system_fingerprint(key.system_info.system_fingerprint);
      }
      if (!key.system_info.vendor_fingerprint.empty()) {
        proto_system->set_vendor_fingerprint(key.system_info.vendor_fingerprint);
      }
      break;
    }
  }
  return idx;
}

uint32_t BranchListProtoWriter::GetBinaryIdx(proto::NativeBranchProfile& profile,
                                             const BinaryKey& key) {
  auto it = binary_to_idx_.find(key);
  if (it != binary_to_idx_.end()) {
    return it->second;
  }
  return AddBinaryToProfile(profile, key);
}

bool BranchListProtoWriter::Write(const NativeBranchProfile& profile) {
  addr_type_ = profile.addr_type;
  switch (profile.source) {
    case TraceSource::ARM_ETE:
      return WriteETM(profile.etm_data);
    case TraceSource::LBR:
      return WriteLBR(profile.lbr_data);
    default:
      LOG(ERROR) << "unknown trace source " << static_cast<int>(profile.source);
      return false;
  }
}

bool BranchListProtoWriter::WriteETM(const ETMBinaryMap& etm_data) {
  if (!is_header_written_ && !WriteHeader()) {
    return false;
  }
  std::unique_ptr<proto::NativeBranchProfile> profile =
      std::make_unique<proto::NativeBranchProfile>();
  InitProfile(*profile, TraceSource::ARM_ETE);

  size_t branch_count = 0;

  for (const auto& [key, binary] : etm_data) {
    uint32_t bin_idx = GetBinaryIdx(*profile, key);
    auto* proto_seqs = profile->add_branch_sequences();
    proto_seqs->set_binary_idx(bin_idx);

    for (const auto& [addr, branch_map] : binary.branch_map) {
      auto* proto_entry = proto_seqs->add_entries();
      proto_entry->set_addr(addr);

      for (const auto& [branch, count] : branch_map) {
        if (branch_count + branch->size() > max_branches_per_message_ && branch_count != 0) {
          if (!WriteProtoProfile(*profile)) {
            return false;
          }
          profile.reset(new proto::NativeBranchProfile);
          InitProfile(*profile, TraceSource::ARM_ETE);
          branch_count = 0;

          bin_idx = GetBinaryIdx(*profile, key);
          proto_seqs = profile->add_branch_sequences();
          proto_seqs->set_binary_idx(bin_idx);
          proto_entry = proto_seqs->add_entries();
          proto_entry->set_addr(addr);
        }
        branch_count += branch->size();

        auto* proto_seq = proto_entry->add_sequences();
        proto_seq->set_branches(ETMBranchToProtoString(*branch));
        proto_seq->set_branch_size(branch->size());
        proto_seq->set_execution_count(count);
      }
    }
  }
  return WriteProtoProfile(*profile);
}

bool BranchListProtoWriter::WriteLBR(const LBRData& lbr_data) {
  if (!is_header_written_ && !WriteHeader()) {
    return false;
  }
  proto::NativeBranchProfile profile;
  InitProfile(profile, TraceSource::LBR);

  for (const auto& binary : lbr_data.binaries) {
    AddBinaryToProfile(profile, binary);
  }

  for (const LBRSample& sample : lbr_data.samples) {
    if (sample.binary_id > lbr_data.binaries.size()) {
      LOG(ERROR) << "binary_id out of range in LBRData";
      return false;
    }

    // Store the sample IP (vaddr_in_file) in instruction_samples
    proto::InstructionSamples* proto_instr_samples = profile.add_instruction_samples();
    auto* proto_instr = proto_instr_samples->add_instructions();
    proto_instr->set_binary_idx(sample.binary_id);
    proto_instr->set_addr(sample.addr_in_file);
    proto_instr->set_execution_count(1);

    proto::BranchEdges proto_branch_edges;
    for (const LBRBranch& branch : sample.branches) {
      if (branch.from_binary_id > lbr_data.binaries.size() ||
          branch.to_binary_id > lbr_data.binaries.size()) {
        continue;
      }
      auto* proto_edge = proto_branch_edges.add_edges();
      proto_edge->set_from_binary_idx(branch.from_binary_id);
      proto_edge->set_from_addr(branch.from_addr_in_file);
      proto_edge->set_to_binary_idx(branch.to_binary_id);
      proto_edge->set_to_addr(branch.to_addr_in_file);
      proto_edge->set_execution_count(1);
    }
    if (proto_branch_edges.edges_size() > 0) {
      *profile.add_branch_edges() = std::move(proto_branch_edges);
    }
  }

  return WriteProtoProfile(profile);
}

bool BranchListProtoWriter::WriteHeader() {
  if (!output_filename_.empty()) {
    output_fp_.reset(fopen(output_filename_.c_str(), "wbe"));
    if (!output_fp_) {
      PLOG(ERROR) << "failed to open " << output_filename_;
      return false;
    }
  } else {
    output_str_->clear();
  }
  if (!WriteData(NATIVE_BRANCH_PROFILE_PROTO_MAGIC.data(),
                 NATIVE_BRANCH_PROFILE_PROTO_MAGIC.size())) {
    return false;
  }
  uint32_t version = 1;
  if (!WriteData(&version, sizeof(version))) {
    return false;
  }
  uint8_t compress = compress_ ? 1 : 0;
  if (!WriteData(&compress, sizeof(compress))) {
    return false;
  }
  is_header_written_ = true;
  return true;
}

bool BranchListProtoWriter::WriteProtoProfile(proto::NativeBranchProfile& profile) {
  std::string s;
  if (!profile.SerializeToString(&s)) {
    LOG(ERROR) << "failed to serialize native branch profile";
    return false;
  }
  if (compress_ && !ZstdCompress(s.data(), s.size(), s)) {
    return false;
  }
  uint32_t msg_size = s.size();
  return WriteData(&msg_size, sizeof(msg_size)) && WriteData(s.data(), s.size());
}

bool BranchListProtoWriter::WriteData(const void* data, size_t size) {
  if (output_fp_) {
    if (fwrite(data, size, 1, output_fp_.get()) != 1) {
      LOG(ERROR) << "failed to write to " << output_filename_;
      return false;
    }
  } else {
    output_str_->insert(output_str_->size(), static_cast<const char*>(data), size);
  }
  return true;
}

std::unique_ptr<BranchListProtoReader> BranchListProtoReader::CreateForFile(
    const std::string& input_filename) {
  return std::unique_ptr<BranchListProtoReader>(new BranchListProtoReader(input_filename, ""));
}

std::unique_ptr<BranchListProtoReader> BranchListProtoReader::CreateForString(
    const std::string& input_str) {
  return std::unique_ptr<BranchListProtoReader>(new BranchListProtoReader("", input_str));
}

bool BranchListProtoReader::Read(NativeBranchProfile& profile) {
  if (!input_filename_.empty()) {
    input_fp_.reset(fopen(input_filename_.c_str(), "rbe"));
    if (!input_fp_) {
      PLOG(ERROR) << "failed to open " << input_filename_;
      return false;
    }
  }

  uint64_t total_size = GetTotalSize();
  if (total_size < 24) {
    LOG(ERROR) << "file too small to be a valid branch list file";
    return false;
  }

  char magic_buffer[28];
  size_t magic_size = static_cast<size_t>(std::min<uint64_t>(sizeof(magic_buffer), total_size));
  if (!ReadData(magic_buffer, magic_size)) {
    return false;
  }

  std::string_view magic(magic_buffer, magic_size);
  if (magic.starts_with(ETM_BRANCH_LIST_PROTO_MAGIC)) {
    // Read old proto format.
    uint32_t version;
    if (magic_size < 28) {
      LOG(ERROR) << "missing version in " << input_filename_;
      return false;
    }
    memcpy(&version, magic_buffer + 24, sizeof(version));
    if (version != 1) {
      LOG(ERROR) << "unsupported version " << version << " in " << input_filename_;
      return false;
    }
    uint8_t compress;
    if (!ReadData(&compress, sizeof(compress))) {
      return false;
    }
    compress_ = compress == 1;
    bool result = ReadProtoBranchListMessages(profile.etm_data, profile.lbr_data);
    if (result) {
      profile.addr_type = AddrType::FILE_VADDR;
      if (!profile.etm_data.empty()) {
        profile.source = TraceSource::ARM_ETE;
      } else if (!profile.lbr_data.samples.empty()) {
        profile.source = TraceSource::LBR;
      }
    }
    return result;
  }

  if (magic != NATIVE_BRANCH_PROFILE_PROTO_MAGIC) {
    LOG(ERROR) << "invalid magic in branch list file";
    return false;
  }
  uint32_t version;
  if (!ReadData(&version, sizeof(version))) {
    return false;
  }
  if (version != 1) {
    LOG(ERROR) << "unsupported version " << version << " in " << input_filename_;
    return false;
  }
  uint8_t compress;
  if (!ReadData(&compress, sizeof(compress))) {
    return false;
  }
  compress_ = compress == 1;
  return ReadProtoProfileMessages(profile);
}

bool BranchListProtoReader::ReadProtoBranchListMessages(ETMBinaryMap& etm_data, LBRData& lbr_data) {
  uint64_t file_offset = 0;
  if (auto offset = GetCurrentOffset(); offset.has_value()) {
    file_offset = offset.value();
  } else {
    return false;
  }
  uint64_t file_size = GetTotalSize();
  while (file_offset < file_size) {
    uint32_t msg_size;
    if (!ReadData(&msg_size, sizeof(msg_size))) {
      return false;
    }
    proto::BranchList proto_branch_list;
    if (!ReadProtoBranchList(msg_size, proto_branch_list)) {
      return false;
    }
    for (size_t i = 0; i < proto_branch_list.etm_data_size(); i++) {
      const proto::ETMBinary& proto_binary = proto_branch_list.etm_data(i);
      if (!AddETMBinary(proto_binary, etm_data)) {
        return false;
      }
    }
    if (proto_branch_list.has_lbr_data()) {
      AddLBRData(proto_branch_list.lbr_data(), lbr_data);
    }
    file_offset += 4 + msg_size;
  }
  return true;
}

bool BranchListProtoReader::ReadProtoProfileMessages(NativeBranchProfile& profile) {
  uint64_t file_offset = 0;
  if (auto offset = GetCurrentOffset(); offset.has_value()) {
    file_offset = offset.value();
  } else {
    return false;
  }
  uint64_t file_size = GetTotalSize();
  bool first_message = true;
  while (file_offset < file_size) {
    uint32_t msg_size;
    if (!ReadData(&msg_size, sizeof(msg_size))) {
      return false;
    }
    proto::NativeBranchProfile proto_profile;
    if (!ReadProtoProfile(msg_size, proto_profile)) {
      return false;
    }
    auto opt_addr_type = GetAddrType(proto_profile.addr_type());
    if (!opt_addr_type) {
      LOG(ERROR) << "unexpected address type " << proto_profile.addr_type();
      return false;
    }
    AddrType msg_addr_type = opt_addr_type.value();

    if (first_message) {
      switch (proto_profile.source()) {
        case proto::NativeBranchProfile::SOURCE_ARM_ETE:
          profile.source = TraceSource::ARM_ETE;
          break;
        case proto::NativeBranchProfile::SOURCE_LBR:
          profile.source = TraceSource::LBR;
          break;
        default:
          profile.source = TraceSource::UNKNOWN;
          break;
      }
      profile.addr_type = msg_addr_type;
      first_message = false;
    } else {
      if (profile.addr_type != msg_addr_type) {
        LOG(ERROR) << "inconsistent address types in profile";
        return false;
      }
    }
    if (!AddNativeBranchProfile(proto_profile, profile.etm_data, profile.lbr_data)) {
      return false;
    }
    file_offset += 4 + msg_size;
  }
  return true;
}

bool BranchListProtoReader::ReadProtoProfile(uint32_t size, proto::NativeBranchProfile& profile) {
  std::string s;
  s.resize(size);
  if (!ReadData(s.data(), size)) {
    return false;
  }
  if (compress_ && !ZstdDecompress(s.data(), s.size(), s)) {
    return false;
  }
  if (!profile.ParseFromString(s)) {
    PLOG(ERROR) << "failed to read NativeBranchProfile msg";
    return false;
  }
  if (calculate_max_branches_per_message_) {
    size_t branch_count = 0;
    for (const auto& seqs : profile.branch_sequences()) {
      for (const auto& entry : seqs.entries()) {
        for (const auto& seq : entry.sequences()) {
          branch_count += seq.branch_size();
        }
      }
    }
    max_branches_per_message_ = std::max(max_branches_per_message_, branch_count);
  }
  return true;
}

bool BranchListProtoReader::AddNativeBranchProfile(const proto::NativeBranchProfile& profile,
                                                   ETMBinaryMap& etm_data, LBRData& lbr_data) {
  std::vector<BinaryKey> keys(profile.binaries_size());

  for (size_t i = 0; i < profile.binaries_size(); ++i) {
    const auto& proto_binary = profile.binaries(i);
    BinaryKey& key = keys[i];
    key.path = proto_binary.path();
    key.build_id = BuildId(proto_binary.build_id());

    if (proto_binary.has_kernel()) {
      key.type = BinaryType::KERNEL;
      key.kernel_info.kernel_start_addr = proto_binary.kernel().kernel_start_addr();
    } else if (proto_binary.has_kernel_module()) {
      key.type = BinaryType::KERNEL_MODULE;
      auto& module_info = key.kernel_module_info;
      const auto& proto_module = proto_binary.kernel_module();
      module_info.memory_start = proto_module.memory_start();
      module_info.memory_end = proto_module.memory_end();
      module_info.memory_symbol_name = proto_module.memory_symbol_name();
      module_info.memory_symbol_addr = proto_module.memory_symbol_addr();
      module_info.memory_symbol_len = proto_module.memory_symbol_len();
    } else if (proto_binary.has_app()) {
      key.type = BinaryType::APP;
      const auto& proto_app = proto_binary.app();
      key.app_info.package_name = proto_app.package_name();
      key.app_info.version_code = proto_app.version_code();
      key.app_info.abi = proto_app.abi();
    } else if (proto_binary.has_system()) {
      key.type = BinaryType::SYSTEM;
      const auto& proto_system = proto_binary.system();
      if (proto_system.has_apex_info()) {
        key.system_info.apex_info.module_name = proto_system.apex_info().module_name();
        key.system_info.apex_info.version_code = proto_system.apex_info().version_code();
      }
      key.system_info.system_fingerprint = proto_system.system_fingerprint();
      key.system_info.vendor_fingerprint = proto_system.vendor_fingerprint();
    } else {
      key.type = BinaryKey::IsAppBinary(key.path) ? BinaryType::APP : BinaryType::SYSTEM;
    }
  }

  for (const auto& proto_seqs : profile.branch_sequences()) {
    uint32_t bin_idx = proto_seqs.binary_idx();
    if (bin_idx >= keys.size()) {
      LOG(ERROR) << "binary_idx out of range in BranchSequences";
      return false;
    }
    const BinaryKey& key = keys[bin_idx];
    ETMBinary& binary = etm_data[key];
    binary.dso_type = key.GetDsoType();
    auto& branch_map = binary.branch_map;

    for (const auto& proto_entry : proto_seqs.entries()) {
      uint64_t addr = proto_entry.addr();
      auto& b_map = branch_map[addr];

      for (const auto& proto_seq : proto_entry.sequences()) {
        std::vector<bool> branch =
            ProtoStringToETMBranch(proto_seq.branches(), proto_seq.branch_size());
        b_map[binary.GetBranch(branch)] = proto_seq.execution_count();
      }
    }
  }

  if (profile.source() == proto::NativeBranchProfile::SOURCE_LBR) {
    std::vector<uint32_t> binary_map(keys.size(), 0);  // Initialize all to 0 (invalid)
    for (size_t i = 1; i < keys.size(); ++i) {         // Start from 1 to skip placeholder
      auto it = std::find(lbr_data.binaries.begin(), lbr_data.binaries.end(), keys[i]);
      if (it != lbr_data.binaries.end()) {
        binary_map[i] = std::distance(lbr_data.binaries.begin(), it) + 1;
      } else {
        lbr_data.binaries.push_back(keys[i]);
        binary_map[i] = lbr_data.binaries.size();
      }
    }

    // 1. Reconstruct LBR samples.
    // LBR data is stored as a list of BranchEdges (each representing a sample's branch stack)
    // and a list of InstructionSamples (each representing a sample's trigger IP).
    // They are stored in the same order, so we can pair them.
    // 1. Reconstruct LBR samples from instruction_samples.
    for (const auto& proto_instr_samples : profile.instruction_samples()) {
      for (const auto& proto_instr : proto_instr_samples.instructions()) {
        if (proto_instr.binary_idx() >= keys.size()) {
          LOG(ERROR) << "binary_idx out of range in InstructionSamples";
          return false;
        }
        LBRSample sample;
        sample.binary_id = binary_map[proto_instr.binary_idx()];
        sample.addr_in_file = proto_instr.addr();
        uint64_t count = proto_instr.execution_count();
        for (size_t c = 0; c < count; ++c) {
          lbr_data.samples.push_back(sample);
        }
      }
    }

    // 2. Reconstruct LBR samples from branch_edges.
    for (const auto& proto_edges : profile.branch_edges()) {
      LBRSample sample;
      for (const auto& proto_edge : proto_edges.edges()) {
        if (proto_edge.from_binary_idx() >= keys.size() ||
            proto_edge.to_binary_idx() >= keys.size()) {
          LOG(ERROR) << "binary_idx out of range in BranchEdges";
          return false;
        }
        LBRBranch branch;
        branch.from_binary_id = binary_map[proto_edge.from_binary_idx()];
        branch.to_binary_id = binary_map[proto_edge.to_binary_idx()];
        branch.from_addr_in_file = proto_edge.from_addr();
        branch.to_addr_in_file = proto_edge.to_addr();
        sample.branches.push_back(branch);
      }

      uint64_t count = 1;
      if (proto_edges.edges_size() > 0) {
        count = proto_edges.edges(0).execution_count();
      }
      for (size_t c = 0; c < count; ++c) {
        lbr_data.samples.push_back(sample);
      }
    }
  }

  return true;
}

bool BranchListProtoReader::AddETMBinary(const proto::ETMBinary& proto_binary,
                                         ETMBinaryMap& etm_data) {
  BinaryKey key(proto_binary.path(), BuildId(proto_binary.build_id()));
  if (proto_binary.has_kernel_info()) {
    key.type = BinaryType::KERNEL;
    key.kernel_info.kernel_start_addr = proto_binary.kernel_info().kernel_start_addr();
  } else if (proto_binary.has_kernel_module_info()) {
    key.type = BinaryType::KERNEL_MODULE;
    auto& module_info = key.kernel_module_info;
    const auto& proto_module = proto_binary.kernel_module_info();
    module_info.memory_start = proto_module.memory_start();
    module_info.memory_end = proto_module.memory_end();
    module_info.memory_symbol_name = proto_module.memory_symbol_name();
    module_info.memory_symbol_addr = proto_module.memory_symbol_addr();
    module_info.memory_symbol_len = proto_module.memory_symbol_len();
  } else {
    key.type = BinaryKey::IsAppBinary(key.path) ? BinaryType::APP : BinaryType::SYSTEM;
  }
  ETMBinary& binary = etm_data[key];
  auto dso_type = ToDsoType(proto_binary.type());
  if (!dso_type) {
    LOG(ERROR) << "invalid binary type " << proto_binary.type();
    return false;
  }
  binary.dso_type = dso_type.value();
  auto& branch_map = binary.branch_map;
  for (size_t i = 0; i < proto_binary.addrs_size(); i++) {
    const auto& proto_addr = proto_binary.addrs(i);
    auto& b_map = branch_map[proto_addr.addr()];
    for (size_t j = 0; j < proto_addr.branches_size(); j++) {
      const auto& proto_branch = proto_addr.branches(j);
      std::vector<bool> branch =
          ProtoStringToETMBranch(proto_branch.branch(), proto_branch.branch_size());
      b_map[binary.GetBranch(branch)] = proto_branch.count();
    }
  }
  return true;
}

void BranchListProtoReader::AddLBRData(const proto::LBRData& proto_lbr_data, LBRData& lbr_data) {
  for (size_t i = 0; i < proto_lbr_data.samples_size(); ++i) {
    const auto& proto_sample = proto_lbr_data.samples(i);
    lbr_data.samples.resize(lbr_data.samples.size() + 1);
    LBRSample& sample = lbr_data.samples.back();
    sample.binary_id = proto_sample.binary_id();
    sample.addr_in_file = proto_sample.vaddr_in_file();
    sample.branches.resize(proto_sample.branches_size());
    for (size_t j = 0; j < proto_sample.branches_size(); ++j) {
      const auto& proto_branch = proto_sample.branches(j);
      LBRBranch& branch = sample.branches[j];
      branch.from_binary_id = proto_branch.from_binary_id();
      branch.to_binary_id = proto_branch.to_binary_id();
      branch.from_addr_in_file = proto_branch.from_vaddr_in_file();
      branch.to_addr_in_file = proto_branch.to_vaddr_in_file();
    }
  }
  for (size_t i = 0; i < proto_lbr_data.binaries_size(); ++i) {
    const auto& proto_binary = proto_lbr_data.binaries(i);
    BinaryKey key(proto_binary.path(), BuildId(proto_binary.build_id()));
    key.type = BinaryKey::IsAppBinary(key.path) ? BinaryType::APP : BinaryType::SYSTEM;
    lbr_data.binaries.emplace_back(std::move(key));
  }
}

bool BranchListProtoReader::ReadProtoBranchList(uint32_t size,
                                                proto::BranchList& proto_branch_list) {
  std::string s;
  s.resize(size);
  if (!ReadData(s.data(), size)) {
    return false;
  }
  if (compress_ && !ZstdDecompress(s.data(), s.size(), s)) {
    return false;
  }
  if (!proto_branch_list.ParseFromString(s)) {
    PLOG(ERROR) << "failed to read ETMBranchList msg";
    return false;
  }
  if (calculate_max_branches_per_message_) {
    size_t branch_count = 0;
    for (size_t i = 0; i < proto_branch_list.etm_data_size(); i++) {
      const proto::ETMBinary& proto_binary = proto_branch_list.etm_data(i);
      for (size_t j = 0; j < proto_binary.addrs_size(); j++) {
        const auto& proto_addr = proto_binary.addrs(j);
        for (size_t k = 0; k < proto_addr.branches_size(); k++) {
          const auto& proto_branch = proto_addr.branches(k);
          branch_count += proto_branch.branch_size();
        }
      }
    }
    max_branches_per_message_ = std::max(max_branches_per_message_, branch_count);
  }
  return true;
}

void BranchListProtoReader::Rewind() {
  if (input_fp_) {
    rewind(input_fp_.get());
  } else {
    input_str_pos_ = 0;
  }
}

bool BranchListProtoReader::ReadData(void* data, size_t size) {
  if (input_fp_) {
    if (fread(data, size, 1, input_fp_.get()) != 1) {
      PLOG(ERROR) << "failed to read " << input_filename_;
      return false;
    }
  } else {
    if (input_str_pos_ + size > input_str_.size()) {
      LOG(ERROR) << "failed to read BranchList from string";
      return false;
    }
    memcpy(data, &input_str_[input_str_pos_], size);
    input_str_pos_ += size;
  }
  return true;
}

std::optional<uint64_t> BranchListProtoReader::GetCurrentOffset() {
  if (input_fp_) {
    long file_offset = ftell(input_fp_.get());
    if (file_offset == -1) {
      PLOG(ERROR) << "failed to call ftell";
      return std::nullopt;
    }
    return file_offset;
  }
  return input_str_pos_;
}

uint64_t BranchListProtoReader::GetTotalSize() {
  if (input_fp_) {
    return GetFileSize(input_filename_);
  }
  return input_str_.size();
}

bool IsNativeBranchProfile(const std::string& filename) {
  std::string mode = std::string("rb") + CLOSE_ON_EXEC_MODE;
  std::unique_ptr<FILE, decltype(&fclose)> fp(fopen(filename.c_str(), mode.c_str()), fclose);
  if (!fp) {
    return false;
  }
  char magic[NATIVE_BRANCH_PROFILE_PROTO_MAGIC.size()] = {0};
  size_t nread = fread(magic, 1, sizeof(magic), fp.get());
  return std::string_view(magic, nread) == NATIVE_BRANCH_PROFILE_PROTO_MAGIC;
}

bool DumpBranchListFile(const std::string& filename, bool binary_info_only) {
  auto reader = BranchListProtoReader::CreateForFile(filename);
  NativeBranchProfile profile;
  if (!reader || !reader->Read(profile)) {
    return false;
  }
  PrintNativeBranchProfile(profile, 0, binary_info_only);
  return true;
}

void PrintNativeBranchProfile(const NativeBranchProfile& profile, size_t base_indent,
                              bool binary_info_only) {
  const ETMBinaryMap& etm_data = profile.etm_data;
  const LBRData& lbr_data = profile.lbr_data;

  if (!etm_data.empty()) {
    std::vector<BinaryKey> sorted_keys;
    for (const auto& [key, _] : etm_data) {
      sorted_keys.emplace_back(key);
    }
    std::sort(sorted_keys.begin(), sorted_keys.end(),
              [](const BinaryKey& key1, const BinaryKey& key2) { return key1.path < key2.path; });
    PrintIndented(base_indent, "etm_data:\n");
    for (size_t i = 0; i < sorted_keys.size(); ++i) {
      const auto& key = sorted_keys[i];
      const auto& binary = etm_data.at(key);
      PrintIndented(base_indent + 1, "binary[{}].path: {}\n", i, key.path);
      PrintIndented(base_indent + 1, "binary[{}].build_id: {}\n", i, key.build_id.ToString());
      PrintIndented(base_indent + 1, "binary[{}].binary_type: {}\n", i,
                    BinaryTypeToString(key.type));
      if (key.type == BinaryType::KERNEL) {
        PrintIndented(base_indent + 1, "binary[{}].kernel_start_addr: 0x{:x}\n", i,
                      key.kernel_info.kernel_start_addr);
      } else if (key.type == BinaryType::KERNEL_MODULE) {
        const auto& module_info = key.kernel_module_info;
        PrintIndented(base_indent + 1, "binary[{}].kernel_module_memory_start: 0x{:x}\n", i,
                      module_info.memory_start);
        PrintIndented(base_indent + 1, "binary[{}].kernel_module_memory_end: 0x{:x}\n", i,
                      module_info.memory_end);
        PrintIndented(base_indent + 1, "binary[{}].kernel_module_memory_symbol_name: {}\n", i,
                      module_info.memory_symbol_name);
        PrintIndented(base_indent + 1, "binary[{}].kernel_module_memory_symbol_addr: 0x{:x}\n", i,
                      module_info.memory_symbol_addr);
        PrintIndented(base_indent + 1, "binary[{}].kernel_module_memory_symbol_len: 0x{:x}\n", i,
                      module_info.memory_symbol_len);
      } else if (key.type == BinaryType::APP) {
        if (!key.app_info.package_name.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].app_package_name: {}\n", i,
                        key.app_info.package_name);
          PrintIndented(base_indent + 1, "binary[{}].app_version_code: {}\n", i,
                        key.app_info.version_code);
        }
        if (!key.app_info.abi.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].app_abi: {}\n", i, key.app_info.abi);
        }
      } else if (key.type == BinaryType::SYSTEM) {
        if (!key.system_info.apex_info.module_name.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].apex_module_name: {}\n", i,
                        key.system_info.apex_info.module_name);
          PrintIndented(base_indent + 1, "binary[{}].apex_version_code: {}\n", i,
                        key.system_info.apex_info.version_code);
        }
        if (!key.system_info.system_fingerprint.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].system_fingerprint: {}\n", i,
                        key.system_info.system_fingerprint);
        }
        if (!key.system_info.vendor_fingerprint.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].vendor_fingerprint: {}\n", i,
                        key.system_info.vendor_fingerprint);
        }
      }
      if (!binary_info_only) {
        PrintIndented(base_indent + 1, "binary[{}].addrs:\n", i);
        size_t addr_id = 0;
        for (const auto& [addr, branches] : binary.GetOrderedBranchMap()) {
          PrintIndented(base_indent + 2, "addr[{}]: 0x{:x}\n", addr_id++, addr);
          size_t branch_id = 0;
          for (const auto& [branch, count] : branches) {
            PrintIndented(base_indent + 3, "branch[{}].branch: {}\n", branch_id,
                          BitsToString(branch));
            PrintIndented(base_indent + 3, "branch[{}].count: {}\n", branch_id++, count);
          }
        }
      }
    }
  }
  if (!binary_info_only && !lbr_data.samples.empty()) {
    PrintIndented(base_indent, "lbr_data:\n");
    for (size_t i = 0; i < lbr_data.samples.size(); ++i) {
      const auto& sample = lbr_data.samples[i];
      PrintIndented(base_indent + 1, "sample[{}].binary_id: {}\n", i, sample.binary_id);
      PrintIndented(base_indent + 1, "sample[{}].addr_in_file: 0x{:x}\n", i, sample.addr_in_file);
      PrintIndented(base_indent + 1, "sample[{}].branches:\n", i);
      for (size_t j = 0; j < sample.branches.size(); ++j) {
        const auto& branch = sample.branches[j];
        PrintIndented(base_indent + 2, "branch[{}].from_binary_id: {}\n", j, branch.from_binary_id);
        PrintIndented(base_indent + 2, "branch[{}].from_addr_in_file: 0x{:x}\n", j,
                      branch.from_addr_in_file);
        PrintIndented(base_indent + 2, "branch[{}].to_binary_id: {}\n", j, branch.to_binary_id);
        PrintIndented(base_indent + 2, "branch[{}].to_addr_in_file: 0x{:x}\n", j,
                      branch.to_addr_in_file);
      }
    }
  }
  if (!lbr_data.binaries.empty()) {
    PrintIndented(base_indent, "lbr_binaries:\n");
    for (size_t i = 0; i < lbr_data.binaries.size(); ++i) {
      const auto& binary = lbr_data.binaries[i];
      PrintIndented(base_indent + 1, "binary[{}].path: {}\n", i, binary.path);
      PrintIndented(base_indent + 1, "binary[{}].build_id: {}\n", i, binary.build_id.ToString());
      if (binary.type == BinaryType::SYSTEM) {
        if (!binary.system_info.system_fingerprint.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].system_fingerprint: {}\n", i,
                        binary.system_info.system_fingerprint);
        }
        if (!binary.system_info.vendor_fingerprint.empty()) {
          PrintIndented(base_indent + 1, "binary[{}].vendor_fingerprint: {}\n", i,
                        binary.system_info.vendor_fingerprint);
        }
      }
    }
  }
}

}  // namespace simpleperf
