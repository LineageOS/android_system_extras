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

#pragma once

#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "ETMDecoder.h"
#include "RegEx.h"
#include "dso.h"
#include "thread_tree.h"
#include "utils/app_utils.h"
#include "utils/math_utils.h"

namespace simpleperf {

enum class BinaryType {
  APP,
  SYSTEM,
  KERNEL,
  KERNEL_MODULE,
};

struct AppBinaryInfo {
  std::string package_name;
  uint64_t version_code = 0;
  std::string abi;

  bool operator==(const AppBinaryInfo& other) const = default;
};

struct ApexInfo {
  std::string module_name;
  uint64_t version_code = 0;

  bool operator==(const ApexInfo& other) const = default;
};

struct SystemBinaryInfo {
  ApexInfo apex_info;
  std::string system_fingerprint;
  std::string vendor_fingerprint;

  bool operator==(const SystemBinaryInfo& other) const = default;
};

struct KernelBinaryInfo {
  uint64_t kernel_start_addr = 0;

  bool operator==(const KernelBinaryInfo& other) const = default;
};

struct KernelModuleInfo {
  uint64_t memory_start = 0;
  uint64_t memory_end = 0;
  std::string memory_symbol_name;
  uint64_t memory_symbol_addr = 0;
  uint64_t memory_symbol_len = 0;

  bool operator==(const KernelModuleInfo& other) const = default;
};

// When processing binary info in an input file, the binaries are identified by their path.
// But this isn't sufficient when merging binary info from multiple input files. Because
// binaries for the same path may be changed between generating input files. So after processing
// each input file, we create BinaryKeys to identify binaries, which consider path, build_id and
// kernel_start_addr (for vmlinux). kernel_start_addr affects how addresses in ETMBinary
// are interpreted for vmlinux.
struct BinaryKey {
  std::string path;
  BuildId build_id;
  BinaryType type = BinaryType::SYSTEM;
  AppBinaryInfo app_info;
  SystemBinaryInfo system_info;
  KernelBinaryInfo kernel_info;
  KernelModuleInfo kernel_module_info;
  static constexpr const char* kAppPathPrefix = "/data/app/";
  static constexpr const char* kApexPathPrefix = "/apex/";

  static bool IsAppBinary(std::string_view path) { return path.starts_with(kAppPathPrefix); }

  static bool IsApexBinary(std::string_view path) { return path.starts_with(kApexPathPrefix); }

  DsoType GetDsoType() const {
    switch (type) {
      case BinaryType::KERNEL:
        return DSO_KERNEL;
      case BinaryType::KERNEL_MODULE:
        return DSO_KERNEL_MODULE;
      default:
        return DSO_ELF_FILE;
    }
  }

  BinaryKey() {}

  BinaryKey(const std::string& path, BuildId build_id, BinaryType type = BinaryType::SYSTEM)
      : path(path), build_id(build_id), type(type) {}

  bool operator==(const BinaryKey& other) const {
    if (path != other.path || build_id != other.build_id || type != other.type) {
      return false;
    }
    switch (type) {
      case BinaryType::APP:
        return app_info == other.app_info;
      case BinaryType::SYSTEM:
        return system_info == other.system_info;
      case BinaryType::KERNEL:
        return kernel_info == other.kernel_info;
      case BinaryType::KERNEL_MODULE:
        return kernel_module_info == other.kernel_module_info;
    }
    return true;
  }
};

struct BinaryKeyHash {
  size_t operator()(const BinaryKey& key) const noexcept {
    size_t seed = 0;
    HashCombine(seed, key.path);
    HashCombine(seed, key.build_id);
    HashCombine(seed, static_cast<int>(key.type));
    switch (key.type) {
      case BinaryType::APP:
        HashCombine(seed, key.app_info.package_name);
        HashCombine(seed, key.app_info.version_code);
        HashCombine(seed, key.app_info.abi);
        break;
      case BinaryType::SYSTEM:
        HashCombine(seed, key.system_info.apex_info.module_name);
        HashCombine(seed, key.system_info.apex_info.version_code);
        if (!key.system_info.system_fingerprint.empty()) {
          HashCombine(seed, key.system_info.system_fingerprint);
        }
        if (!key.system_info.vendor_fingerprint.empty()) {
          HashCombine(seed, key.system_info.vendor_fingerprint);
        }
        break;
      case BinaryType::KERNEL:
        if (key.kernel_info.kernel_start_addr != 0) {
          HashCombine(seed, key.kernel_info.kernel_start_addr);
        }
        break;
      case BinaryType::KERNEL_MODULE:
        if (key.kernel_module_info.memory_start != 0) {
          HashCombine(seed, key.kernel_module_info.memory_start);
          HashCombine(seed, key.kernel_module_info.memory_end);
        }
        break;
    }
    return seed;
  }
};

class BinaryKeyBuilder {
 public:
  virtual ~BinaryKeyBuilder() = default;
  void SetKernelStartAddr(uint64_t kernel_start_addr) { kernel_start_addr_ = kernel_start_addr; }
  void SetRequireBuildId(bool require_build_id) { require_build_id_ = require_build_id; }
  void SetReadVersionCode(bool read_version_code) { read_version_code_ = read_version_code; }
  virtual bool IsProfileableAppUid(uint32_t uid) const;
  BinaryKey Build(Dso* dso) const;

  // Parses APEX module name from APEX binary path (e.g., /apex/com.android.runtime/bin/linker64).
  static std::string GetApexModuleNameFromApexPath(std::string_view path);
  // Parses package name from app binary path (e.g.,
  // /data/app/~~hash/com.example.app-hash/base.apk).
  static std::string GetPackageNameFromAppPath(std::string_view path);
  // Parses ABI from app binary path (e.g.,
  // /data/app/~~hash/com.example.app-hash/base.apk!/lib/arm64-v8a/libfoo.so -> "arm64-v8a").
  static std::string GetAbiFromAppPath(std::string_view path);

 protected:
  virtual std::string GetSystemProperty(const std::string& key) const;
  virtual void ReadBuildIdFromFile(const Dso& dso, BuildId& build_id) const;
  virtual uint64_t GetApexVersionCode(const std::string& module_name) const;
  virtual uint64_t GetAppVersionCode(const std::string& package_name) const;
  const std::unordered_map<std::string, AppInfo>& GetCachedAppInfoMap() const;

  mutable std::optional<std::unordered_map<std::string, AppInfo>> app_info_map_;

 private:
  BinaryKey CreateKey(const Dso& dso, BinaryType type, bool read_build_id = true) const;
  BinaryKey BuildKernelKey(Dso* dso) const;
  BinaryKey BuildKernelModuleKey(Dso* dso) const;
  BinaryKey BuildAppKey(Dso* dso) const;
  BinaryKey BuildSystemKey(Dso* dso) const;

  uint64_t kernel_start_addr_ = 0;
  bool require_build_id_ = false;
  bool read_version_code_ = false;
  mutable std::optional<std::string> system_fingerprint_;
  mutable std::optional<std::string> vendor_fingerprint_;
  mutable std::optional<std::unordered_map<std::string, uint64_t>> apex_version_map_;
  mutable std::optional<std::unordered_set<uint32_t>> profileable_app_ids_;
};

class BinaryFilter {
 public:
  BinaryFilter(const RegEx* binary_name_regex) : binary_name_regex_(binary_name_regex) {}

  void SetRegex(const RegEx* binary_name_regex) {
    binary_name_regex_ = binary_name_regex;
    dso_filter_cache_.clear();
  }

  bool Filter(const Dso* dso) {
    auto lookup = dso_filter_cache_.find(dso);
    if (lookup != dso_filter_cache_.end()) {
      return lookup->second;
    }
    bool match = Filter(dso->Path());
    dso_filter_cache_.insert({dso, match});
    return match;
  }

  bool Filter(const std::string& path) {
    return binary_name_regex_ == nullptr || binary_name_regex_->Search(path);
  }

 private:
  const RegEx* binary_name_regex_;
  std::unordered_map<const Dso*, bool> dso_filter_cache_;
};

using ETMBranch = std::vector<bool>;

struct ETMBranchHash {
  size_t operator()(const ETMBranch* b) const { return std::hash<ETMBranch>{}(*b); }
};

struct ETMBranchEqual {
  bool operator()(const ETMBranch* a, const ETMBranch* b) const { return *a == *b; }
};

using UnorderedETMBranchMap = std::unordered_map<
    uint64_t, std::unordered_map<const ETMBranch*, uint64_t, ETMBranchHash, ETMBranchEqual>>;

struct ETMBinary {
  DsoType dso_type = DSO_UNKNOWN_FILE;
  UnorderedETMBranchMap branch_map;
  std::unordered_set<ETMBranch> branch_pool;

  ETMBinary() = default;
  ~ETMBinary() = default;

  ETMBinary(const ETMBinary& other) = delete;
  ETMBinary& operator=(const ETMBinary& other) = delete;

  ETMBinary(ETMBinary&&) = default;
  ETMBinary& operator=(ETMBinary&&) = default;

  const ETMBranch* GetBranch(const ETMBranch& branch) {
    return &(*branch_pool.insert(branch).first);
  }

  void Merge(const ETMBinary& other) {
    for (const auto& [addr, other_b_map] : other.branch_map) {
      auto& my_b_map = branch_map[addr];
      for (const auto& [branch_ptr, count] : other_b_map) {
        const ETMBranch* my_branch_ptr = GetBranch(*branch_ptr);
        OverflowSafeAdd(my_b_map[my_branch_ptr], count);
      }
    }
  }

  ETMBranchMap GetOrderedBranchMap() const {
    ETMBranchMap result;
    for (const auto& p : branch_map) {
      uint64_t addr = p.first;
      const auto& b_map = p.second;
      std::map<std::vector<bool>, uint64_t> ordered_map;
      for (const auto& [branch_ptr, count] : b_map) {
        ordered_map[*branch_ptr] = count;
      }
      result[addr] = std::move(ordered_map);
    }
    return result;
  }
};

enum class TraceSource {
  UNKNOWN = 0,
  ARM_ETE = 1,
  ARM_BRBE = 2,
  ARM_SPE = 3,
  LBR = 4,
};

enum class AddrType {
  FILE_VADDR = 0,
  FILE_OFFSET = 1,
};

using ETMBinaryMap = std::unordered_map<BinaryKey, ETMBinary, BinaryKeyHash>;
bool ETMBinaryMapToString(ETMBinaryMap&& binary_map, std::string& s, AddrType addr_type);

// Convert ETM data into branch lists while recording.
class ETMBranchListGenerator {
 public:
  static std::unique_ptr<ETMBranchListGenerator> Create(bool dump_maps_from_proc);

  virtual ~ETMBranchListGenerator();
  virtual void SetExcludePid(pid_t pid) = 0;
  virtual void SetBinaryFilter(const RegEx* binary_name_regex) = 0;
  virtual bool ProcessRecord(const Record& r, bool& consumed) = 0;
  virtual ETMBinaryMap GetETMBinaryMap() = 0;
};

struct LBRBranch {
  // If from_binary_id >= 1, it refers to LBRData.binaries[from_binary_id - 1]. Otherwise, it's
  // invalid.
  uint32_t from_binary_id = 0;
  // If to_binary_id >= 1, it refers to LBRData.binaries[to_binary_id - 1]. Otherwise, it's invalid.
  uint32_t to_binary_id = 0;
  uint64_t from_addr_in_file = 0;
  uint64_t to_addr_in_file = 0;
};

struct LBRSample {
  // If binary_id >= 1, it refers to LBRData.binaries[binary_id - 1]. Otherwise, it's invalid.
  uint32_t binary_id = 0;
  uint64_t addr_in_file = 0;
  std::vector<LBRBranch> branches;
};

struct LBRData {
  std::vector<LBRSample> samples;
  std::vector<BinaryKey> binaries;
};

struct NativeBranchProfile {
  TraceSource source = TraceSource::UNKNOWN;
  AddrType addr_type = AddrType::FILE_VADDR;
  ETMBinaryMap etm_data;
  LBRData lbr_data;

  static NativeBranchProfile FromETMBinaryMap(ETMBinaryMap&& etm_data, AddrType addr_type);
  static NativeBranchProfile FromLBRData(LBRData&& lbr_data, AddrType addr_type);
};

bool StringToNativeBranchProfile(const std::string& s, NativeBranchProfile& profile);

namespace proto {
class BranchList;
class ETMBinary;
class LBRData;
class NativeBranchProfile;
}  // namespace proto

class BranchListProtoWriter {
 private:
  // This value is choosen to prevent exceeding the 2GB size limit for a protobuf message.
  static constexpr size_t kMaxBranchesPerMessage = 100000000;

 public:
  static std::unique_ptr<BranchListProtoWriter> CreateForFile(
      const std::string& output_filename, bool compress,
      size_t max_branches_per_message = kMaxBranchesPerMessage);
  static std::unique_ptr<BranchListProtoWriter> CreateForString(
      std::string* output_str, bool compress,
      size_t max_branches_per_message = kMaxBranchesPerMessage);

  bool Write(const NativeBranchProfile& profile);

 private:
  BranchListProtoWriter(const std::string& output_filename, std::string* output_str, bool compress,
                        size_t max_branches_per_message)
      : output_filename_(output_filename),
        compress_(compress),
        max_branches_per_message_(max_branches_per_message),
        output_fp_(nullptr, fclose),
        output_str_(output_str) {}

  bool WriteHeader();
  bool WriteProtoProfile(proto::NativeBranchProfile& profile);
  bool WriteData(const void* data, size_t size);
  void InitProfile(proto::NativeBranchProfile& profile, TraceSource source);
  bool WriteETM(const ETMBinaryMap& etm_data);
  bool WriteLBR(const LBRData& lbr_data);
  uint32_t GetBinaryIdx(proto::NativeBranchProfile& profile, const BinaryKey& key);
  uint32_t AddBinaryToProfile(proto::NativeBranchProfile& profile, const BinaryKey& key);

  const std::string output_filename_;
  const bool compress_;
  const size_t max_branches_per_message_;
  std::unique_ptr<FILE, decltype(&fclose)> output_fp_;
  std::string* output_str_;
  bool is_header_written_ = false;
  std::unordered_map<BinaryKey, uint32_t, BinaryKeyHash> binary_to_idx_;
  AddrType addr_type_ = AddrType::FILE_VADDR;
};

class BranchListProtoReader {
 public:
  static std::unique_ptr<BranchListProtoReader> CreateForFile(const std::string& input_filename);
  static std::unique_ptr<BranchListProtoReader> CreateForString(const std::string& input_str);
  bool Read(NativeBranchProfile& profile);

  // only for testing
  void CalculateMaxBranchesPerMessage() { calculate_max_branches_per_message_ = true; }
  size_t GetMaxBranchesPerMessage() const { return max_branches_per_message_; }

 private:
  BranchListProtoReader(const std::string& input_filename, const std::string& input_str)
      : input_filename_(input_filename), input_fp_(nullptr, fclose), input_str_(input_str) {}
  bool ReadProtoBranchList(uint32_t size, proto::BranchList& proto_branch_list);
  bool AddETMBinary(const proto::ETMBinary& proto_binary, ETMBinaryMap& etm_data);
  void AddLBRData(const proto::LBRData& proto_lbr_data, LBRData& lbr_data);
  bool ReadProtoBranchListMessages(ETMBinaryMap& etm_data, LBRData& lbr_data);
  bool ReadProtoProfileMessages(NativeBranchProfile& profile);
  bool ReadProtoProfile(uint32_t size, proto::NativeBranchProfile& profile);
  bool AddNativeBranchProfile(const proto::NativeBranchProfile& profile, ETMBinaryMap& etm_data,
                              LBRData& lbr_data);
  void Rewind();
  bool ReadData(void* data, size_t size);
  std::optional<uint64_t> GetCurrentOffset();
  uint64_t GetTotalSize();

  const std::string input_filename_;
  std::unique_ptr<FILE, decltype(&fclose)> input_fp_;
  const std::string& input_str_;
  size_t input_str_pos_ = 0;
  bool compress_ = false;
  bool calculate_max_branches_per_message_ = false;
  size_t max_branches_per_message_ = 0;
};

bool IsNativeBranchProfile(const std::string& filename);
bool DumpBranchListFile(const std::string& filename, bool binary_info_only = false);
void PrintNativeBranchProfile(const NativeBranchProfile& profile, size_t base_indent,
                              bool binary_info_only = false);

// for testing
std::string ETMBranchToProtoString(const std::vector<bool>& branch);
std::vector<bool> ProtoStringToETMBranch(const std::string& s, size_t bit_size);

}  // namespace simpleperf
