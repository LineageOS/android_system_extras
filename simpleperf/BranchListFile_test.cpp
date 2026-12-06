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

#include <gtest/gtest.h>

#include "BranchListFile.h"
#include "get_test_data.h"

using namespace simpleperf;

// @CddTest = 6.1/C-0-2
TEST(BranchListFile, etm_branch_to_proto_string) {
  std::vector<bool> branch;
  for (size_t i = 0; i < 100; i++) {
    branch.push_back(i % 2 == 0);
    std::string s = ETMBranchToProtoString(branch);
    for (size_t j = 0; j <= i; j++) {
      bool b = s[j >> 3] & (1 << (j & 7));
      ASSERT_EQ(b, branch[j]);
    }
    std::vector<bool> branch2 = ProtoStringToETMBranch(s, branch.size());
    ASSERT_EQ(branch, branch2);
  }
}

TEST(BranchListFile, ProtoStringToETMBranch_out_of_bounds) {
  std::string s = "a";  // 1 byte = 8 bits
  // If we request 9 bits, it should not crash, and the 9th bit should be false.
  std::vector<bool> branch = ProtoStringToETMBranch(s, 9);
  ASSERT_EQ(branch.size(), 9);
  ASSERT_EQ(branch[8], false);
}

static bool IsETMDataEqual(ETMBinaryMap& data1, ETMBinaryMap& data2) {
  if (data1.size() != data2.size()) {
    return false;
  }
  for (const auto& [key, binary1] : data1) {
    auto it = data2.find(key);
    if (it == data2.end()) {
      return false;
    }
    ETMBinary& binary2 = it->second;
    if (binary1.dso_type != binary2.dso_type) {
      return false;
    }
    const UnorderedETMBranchMap& branch_map1 = binary1.branch_map;
    const UnorderedETMBranchMap& branch_map2 = binary2.branch_map;
    if (branch_map1.size() != branch_map2.size()) {
      return false;
    }
    for (const auto& [addr, b_map1] : branch_map1) {
      auto it2 = branch_map2.find(addr);
      if (it2 == branch_map2.end()) {
        return false;
      }
      const auto& b_map2 = it2->second;
      if (b_map1.size() != b_map2.size()) {
        return false;
      }
      for (const auto& [branch, count1] : b_map1) {
        auto it3 = b_map2.find(branch);
        if (it3 == b_map2.end()) {
          return false;
        }
        if (count1 != it3->second) {
          return false;
        }
      }
    }
  }
  return true;
}

static ETMBinaryMap CopyETMData(const ETMBinaryMap& src) {
  ETMBinaryMap dest;
  for (const auto& [key, src_binary] : src) {
    ETMBinary& dest_binary = dest[key];
    dest_binary.dso_type = src_binary.dso_type;
    for (const auto& [addr, src_b_map] : src_binary.branch_map) {
      auto& dest_b_map = dest_binary.branch_map[addr];
      for (const auto& [branch_ptr, count] : src_b_map) {
        dest_b_map[dest_binary.GetBranch(*branch_ptr)] = count;
      }
    }
  }
  return dest;
}

namespace simpleperf {
static bool operator<(const LBRBranch& b1, const LBRBranch& b2) {
  if (b1.from_binary_id != b2.from_binary_id) return b1.from_binary_id < b2.from_binary_id;
  if (b1.to_binary_id != b2.to_binary_id) return b1.to_binary_id < b2.to_binary_id;
  if (b1.from_addr_in_file != b2.from_addr_in_file)
    return b1.from_addr_in_file < b2.from_addr_in_file;
  return b1.to_addr_in_file < b2.to_addr_in_file;
}
static bool operator==(const LBRBranch& b1, const LBRBranch& b2) {
  return b1.from_binary_id == b2.from_binary_id && b1.to_binary_id == b2.to_binary_id &&
         b1.from_addr_in_file == b2.from_addr_in_file && b1.to_addr_in_file == b2.to_addr_in_file;
}
}  // namespace simpleperf

static bool IsLBRDataEqual(const LBRData& data1, const LBRData& data2) {
  if (data1.binaries != data2.binaries) {
    return false;
  }

  using InstKey = std::pair<uint32_t, uint64_t>;
  std::map<InstKey, size_t> inst_counts1, inst_counts2;
  std::map<std::vector<LBRBranch>, size_t> branch_counts1, branch_counts2;

  auto get_counts = [](const LBRData& data, std::map<InstKey, size_t>& inst_counts,
                       std::map<std::vector<LBRBranch>, size_t>& branch_counts) {
    for (const auto& sample : data.samples) {
      if (sample.binary_id != 0 && sample.addr_in_file != 0) {
        inst_counts[{sample.binary_id, sample.addr_in_file}]++;
      }
      if (!sample.branches.empty()) {
        branch_counts[sample.branches]++;
      }
    }
  };

  get_counts(data1, inst_counts1, branch_counts1);
  get_counts(data2, inst_counts2, branch_counts2);

  return inst_counts1 == inst_counts2 && branch_counts1 == branch_counts2;
}

// @CddTest = 6.1/C-0-2
TEST(BranchListProtoReaderWriter, smoke) {
  ETMBinaryMap etm_data;
  ETMBinary& binary = etm_data[BinaryKey("fake_binary", BuildId())];
  binary.dso_type = DSO_ELF_FILE;
  UnorderedETMBranchMap& branch_map = binary.branch_map;
  for (size_t addr = 0; addr <= 100; addr++) {
    auto& b_map = branch_map[addr];
    size_t branch_count = addr;
    for (size_t i = 1; i <= branch_count; i++) {
      std::vector<bool> branch(i, false);
      for (size_t j = 0; j < branch.size(); j += 2) {
        branch[j] = true;
      }
      b_map[binary.GetBranch(branch)] = i;
    }
  }
  LBRData lbr_data;
  lbr_data.binaries.emplace_back(BinaryKey("binary1", BuildId()));
  lbr_data.binaries.emplace_back(BinaryKey("binary2", BuildId()));
  for (uint64_t from_addr = 0; from_addr <= 10; from_addr++) {
    for (uint64_t to_addr = 100; to_addr <= 110; to_addr++) {
      LBRBranch branch = {1, 2, from_addr, to_addr};
      LBRSample sample = {1, from_addr, {branch}};
      lbr_data.samples.emplace_back(sample);
    }
  }

  TemporaryFile tmpfile;
  close(tmpfile.fd);
  for (size_t max_branches_per_message : {100}) {
    for (AddrType addr_type : {AddrType::FILE_VADDR, AddrType::FILE_OFFSET}) {
      for (bool compress : {false, true}) {
        auto writer =
            BranchListProtoWriter::CreateForFile(tmpfile.path, compress, max_branches_per_message);
        ASSERT_TRUE(writer);
        ETMBinaryMap etm_copy = CopyETMData(etm_data);
        ASSERT_TRUE(
            writer->Write(NativeBranchProfile::FromETMBinaryMap(std::move(etm_copy), addr_type)));
        LBRData lbr_copy = lbr_data;
        ASSERT_TRUE(
            writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_copy), addr_type)));
        writer = nullptr;
        auto reader = BranchListProtoReader::CreateForFile(tmpfile.path);
        ASSERT_TRUE(reader);
        reader->CalculateMaxBranchesPerMessage();
        NativeBranchProfile read_profile;
        ASSERT_TRUE(reader->Read(read_profile));
        ASSERT_EQ(read_profile.addr_type, addr_type);
        ASSERT_TRUE(IsETMDataEqual(etm_data, read_profile.etm_data));
        ASSERT_TRUE(IsLBRDataEqual(lbr_data, read_profile.lbr_data));
        ASSERT_LE(reader->GetMaxBranchesPerMessage(), max_branches_per_message);
      }
    }
  }

  for (size_t max_branches_per_message : {100, 100000000}) {
    for (AddrType addr_type : {AddrType::FILE_VADDR, AddrType::FILE_OFFSET}) {
      for (bool compress : {false, true}) {
        std::string s;
        auto writer =
            BranchListProtoWriter::CreateForString(&s, compress, max_branches_per_message);
        ASSERT_TRUE(writer);
        ETMBinaryMap etm_copy = CopyETMData(etm_data);
        ASSERT_TRUE(
            writer->Write(NativeBranchProfile::FromETMBinaryMap(std::move(etm_copy), addr_type)));
        LBRData lbr_copy = lbr_data;
        ASSERT_TRUE(
            writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_copy), addr_type)));
        writer = nullptr;
        auto reader = BranchListProtoReader::CreateForString(s);
        ASSERT_TRUE(reader);
        reader->CalculateMaxBranchesPerMessage();
        NativeBranchProfile read_profile;
        ASSERT_TRUE(reader->Read(read_profile));
        ASSERT_EQ(read_profile.addr_type, addr_type);
        ASSERT_TRUE(IsETMDataEqual(etm_data, read_profile.etm_data));
        ASSERT_TRUE(IsLBRDataEqual(lbr_data, read_profile.lbr_data));
        ASSERT_LE(reader->GetMaxBranchesPerMessage(), max_branches_per_message);
      }
    }
  }
}

TEST(BranchListFile, binary_key_refactor_types) {
  LBRData lbr_data;
  BinaryKey app_key("/data/app/test.apk", BuildId("0123"), BinaryType::APP);
  app_key.app_info.package_name = "com.test.app";
  app_key.app_info.version_code = 123;
  app_key.app_info.abi = "arm64-v8a";
  lbr_data.binaries.push_back(app_key);

  BinaryKey system_key("/system/bin/surfaceflinger", BuildId("4567"), BinaryType::SYSTEM);
  system_key.system_info.apex_info.module_name = "test.apex";
  system_key.system_info.apex_info.version_code = 1;
  lbr_data.binaries.push_back(system_key);

  BinaryKey kernel_key("vmlinux", BuildId("89ab"), BinaryType::KERNEL);
  kernel_key.kernel_info.kernel_start_addr = 0x80000000;
  lbr_data.binaries.push_back(kernel_key);

  BinaryKey module_key("/lib/modules/test.ko", BuildId("cdef"), BinaryType::KERNEL_MODULE);
  module_key.kernel_module_info.memory_start = 0xf0000000;
  module_key.kernel_module_info.memory_end = 0xf0001000;
  module_key.kernel_module_info.memory_symbol_name = "init_module";
  module_key.kernel_module_info.memory_symbol_addr = 0xf0000100;
  module_key.kernel_module_info.memory_symbol_len = 0x50;
  lbr_data.binaries.push_back(module_key);

  LBRSample sample = {1, 0x1000, {{1, 2, 0x1000, 0x2000}}};
  lbr_data.samples.push_back(sample);

  std::string s;
  auto writer = BranchListProtoWriter::CreateForString(&s, false);
  ASSERT_TRUE(writer);
  ASSERT_TRUE(
      writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_data), AddrType::FILE_OFFSET)));
  writer = nullptr;

  auto reader = BranchListProtoReader::CreateForString(s);
  ASSERT_TRUE(reader);
  NativeBranchProfile read_profile;
  ASSERT_TRUE(reader->Read(read_profile));
  ASSERT_EQ(read_profile.lbr_data.binaries.size(), 4u);

  EXPECT_EQ(read_profile.lbr_data.binaries[0], app_key);
  EXPECT_EQ(read_profile.lbr_data.binaries[1], system_key);
  EXPECT_EQ(read_profile.lbr_data.binaries[2], kernel_key);
  EXPECT_EQ(read_profile.lbr_data.binaries[3], module_key);
}

TEST(BranchListFile, binary_key_builder_types) {
  BinaryKeyBuilder builder;
  std::unique_ptr<Dso> kernel_dso = Dso::CreateDso(DSO_KERNEL, "vmlinux");
  ASSERT_TRUE(kernel_dso);
  builder.SetKernelStartAddr(0x80000000);
  BinaryKey kernel_key = builder.Build(kernel_dso.get());
  EXPECT_EQ(kernel_key.type, BinaryType::KERNEL);
  EXPECT_EQ(kernel_key.kernel_info.kernel_start_addr, 0x80000000u);

  std::unique_ptr<Dso> app_dso = Dso::CreateDso(DSO_ELF_FILE, "/data/app/com.example/base.apk");
  ASSERT_TRUE(app_dso);
  BinaryKey app_key = builder.Build(app_dso.get());
  EXPECT_EQ(app_key.type, BinaryType::APP);

  std::unique_ptr<Dso> system_dso = Dso::CreateDso(DSO_ELF_FILE, "/system/bin/surfaceflinger");
  ASSERT_TRUE(system_dso);
  BinaryKey system_key = builder.Build(system_dso.get());
  EXPECT_EQ(system_key.type, BinaryType::SYSTEM);

  std::unique_ptr<Dso> apex_dso =
      Dso::CreateDso(DSO_ELF_FILE, "/apex/com.android.runtime/bin/linker64");
  ASSERT_TRUE(apex_dso);
  BinaryKey apex_key = builder.Build(apex_dso.get());
  EXPECT_EQ(apex_key.type, BinaryType::SYSTEM);
}

TEST(BranchListFile, system_binary_fingerprints) {
  LBRData lbr_data;
  BinaryKey system_key("/system/lib64/libc.so", BuildId(), BinaryType::SYSTEM);
  system_key.system_info.system_fingerprint =
      "generic/aosp_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys";
  system_key.system_info.vendor_fingerprint =
      "generic/vendor_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys";
  lbr_data.binaries.push_back(system_key);

  LBRSample sample = {1, 0x1000, {{1, 1, 0x1000, 0x2000}}};
  lbr_data.samples.push_back(sample);

  std::string s;
  auto writer = BranchListProtoWriter::CreateForString(&s, false);
  ASSERT_TRUE(writer);
  ASSERT_TRUE(
      writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_data), AddrType::FILE_OFFSET)));
  writer = nullptr;

  auto reader = BranchListProtoReader::CreateForString(s);
  ASSERT_TRUE(reader);
  NativeBranchProfile read_profile;
  ASSERT_TRUE(reader->Read(read_profile));
  ASSERT_EQ(read_profile.lbr_data.binaries.size(), 1u);

  EXPECT_EQ(read_profile.lbr_data.binaries[0], system_key);
  EXPECT_EQ(read_profile.lbr_data.binaries[0].system_info.system_fingerprint,
            system_key.system_info.system_fingerprint);
  EXPECT_EQ(read_profile.lbr_data.binaries[0].system_info.vendor_fingerprint,
            system_key.system_info.vendor_fingerprint);
}

namespace {

class MockBinaryKeyBuilder : public BinaryKeyBuilder {
 public:
  const std::vector<std::string>& GetBuildIdQueriedPaths() const { return build_id_queried_paths_; }
  void ClearQueriedPaths() { build_id_queried_paths_.clear(); }
  void SetAppInfoMap(const std::unordered_map<std::string, AppInfo>& map) { app_info_map_ = map; }

 protected:
  std::string GetSystemProperty(const std::string& key) const override {
    if (key == "ro.build.fingerprint") {
      return "generic/aosp_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys";
    }
    if (key == "ro.vendor.build.fingerprint") {
      return "generic/vendor_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys";
    }
    return "";
  }

  void ReadBuildIdFromFile(const Dso& dso, BuildId& build_id) const override {
    build_id_queried_paths_.push_back(dso.Path());
    if (dso.Path() == "/apex/com.android.runtime/bin/linker64") {
      build_id = BuildId("0123456789abcdef0123456789abcdef");
      return;
    }
    if (dso.Path() == "/system/bin/surfaceflinger") {
      build_id = BuildId("abcdefabcdefabcdefabcdefabcdefab");
      return;
    }
    BinaryKeyBuilder::ReadBuildIdFromFile(dso, build_id);
  }

  uint64_t GetApexVersionCode(const std::string& module_name) const override {
    if (module_name == "com.android.runtime") {
      return 340000000;
    }
    return BinaryKeyBuilder::GetApexVersionCode(module_name);
  }

  uint64_t GetAppVersionCode(const std::string& package_name) const override {
    if (package_name == "com.example.sample.tunnel") {
      return 100200;
    }
    return BinaryKeyBuilder::GetAppVersionCode(package_name);
  }

 private:
  mutable std::vector<std::string> build_id_queried_paths_;
};

}  // namespace

TEST(BranchListFile, binary_key_builder_fingerprints) {
  MockBinaryKeyBuilder builder;
  std::unique_ptr<Dso> system_dso = Dso::CreateDso(DSO_ELF_FILE, "/system/bin/surfaceflinger");
  ASSERT_TRUE(system_dso);

  // When require_build_id is false for a non-APEX system binary, fingerprints are populated and
  // build id extraction is skipped.
  builder.ClearQueriedPaths();
  builder.SetRequireBuildId(false);
  BinaryKey key_no_build_id = builder.Build(system_dso.get());
  EXPECT_EQ(key_no_build_id.type, BinaryType::SYSTEM);
  EXPECT_EQ(key_no_build_id.system_info.system_fingerprint,
            "generic/aosp_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys");
  EXPECT_EQ(key_no_build_id.system_info.vendor_fingerprint,
            "generic/vendor_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys");
  EXPECT_TRUE(key_no_build_id.build_id.IsEmpty());
  EXPECT_TRUE(builder.GetBuildIdQueriedPaths().empty());

  // When require_build_id is true for the same system binary, GetBuildId is explicitly invoked.
  builder.ClearQueriedPaths();
  builder.SetRequireBuildId(true);
  BinaryKey key_require_build_id = builder.Build(system_dso.get());
  EXPECT_EQ(key_require_build_id.build_id, BuildId("abcdefabcdefabcdefabcdefabcdefab"));
  ASSERT_EQ(builder.GetBuildIdQueriedPaths().size(), 1u);
  EXPECT_EQ(builder.GetBuildIdQueriedPaths()[0], "/system/bin/surfaceflinger");

  // For APEX binary, fingerprints are preserved along with real build id regardless of
  // require_build_id.
  std::unique_ptr<Dso> apex_dso =
      Dso::CreateDso(DSO_ELF_FILE, "/apex/com.android.runtime/bin/linker64");
  ASSERT_TRUE(apex_dso);
  builder.ClearQueriedPaths();
  builder.SetRequireBuildId(false);
  BinaryKey apex_key = builder.Build(apex_dso.get());
  EXPECT_EQ(apex_key.system_info.system_fingerprint,
            "generic/aosp_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys");
  EXPECT_EQ(apex_key.system_info.vendor_fingerprint,
            "generic/vendor_phone/phone:VanillaIceCream/ABC.260601.001/12345:userdebug/test-keys");
  EXPECT_EQ(apex_key.build_id, BuildId("0123456789abcdef0123456789abcdef"));
  ASSERT_EQ(builder.GetBuildIdQueriedPaths().size(), 1u);
  EXPECT_EQ(builder.GetBuildIdQueriedPaths()[0], "/apex/com.android.runtime/bin/linker64");
}

TEST(BranchListFile, binary_key_builder_version_code) {
  EXPECT_EQ(
      BinaryKeyBuilder::GetApexModuleNameFromApexPath("/apex/com.android.runtime/bin/linker64"),
      "com.android.runtime");
  EXPECT_EQ(BinaryKeyBuilder::GetApexModuleNameFromApexPath(
                "/apex/com.android.runtime@340000000/bin/linker64"),
            "com.android.runtime");
  EXPECT_EQ(BinaryKeyBuilder::GetApexModuleNameFromApexPath("/system/bin/surfaceflinger"), "");

  EXPECT_EQ(
      BinaryKeyBuilder::GetPackageNameFromAppPath(
          "/data/app/~~hash/com.example.sample.tunnel-hash/base.apk!/lib/arm64-v8a/libgame.so"),
      "com.example.sample.tunnel");
  EXPECT_EQ(BinaryKeyBuilder::GetPackageNameFromAppPath(
                "/data/app/~~mN7Pf5kEviNetN0jnm_u3w==/"
                "com.android.profcollectd.testapp--YHA3iPl7sICriAqIKyNPg==/"
                "base.apk!/lib/arm64-v8a/libprofcollectd_test_jni.so"),
            "com.android.profcollectd.testapp");
  EXPECT_EQ(BinaryKeyBuilder::GetPackageNameFromAppPath("/data/app/com.example.app-1/base.apk"),
            "com.example.app");
  EXPECT_EQ(BinaryKeyBuilder::GetPackageNameFromAppPath("/data/app/com.example.app/base.apk"),
            "com.example.app");
  EXPECT_EQ(BinaryKeyBuilder::GetPackageNameFromAppPath("/system/bin/surfaceflinger"), "");

  EXPECT_EQ(
      BinaryKeyBuilder::GetAbiFromAppPath(
          "/data/app/~~hash/com.example.sample.tunnel-hash/base.apk!/lib/arm64-v8a/libgame.so"),
      "arm64-v8a");
  EXPECT_EQ(BinaryKeyBuilder::GetAbiFromAppPath("/data/app/com.example.app-1/base.apk"), "");
  EXPECT_EQ(BinaryKeyBuilder::GetAbiFromAppPath("/system/bin/surfaceflinger"), "");

  MockBinaryKeyBuilder builder;
  builder.SetReadVersionCode(true);

  std::unique_ptr<Dso> apex_dso =
      Dso::CreateDso(DSO_ELF_FILE, "/apex/com.android.runtime/bin/linker64");
  ASSERT_TRUE(apex_dso);
  BinaryKey apex_key = builder.Build(apex_dso.get());
  EXPECT_EQ(apex_key.type, BinaryType::SYSTEM);
  EXPECT_EQ(apex_key.system_info.apex_info.module_name, "com.android.runtime");
  EXPECT_EQ(apex_key.system_info.apex_info.version_code, 340000000u);

  std::unique_ptr<Dso> app_dso = Dso::CreateDso(
      DSO_ELF_FILE,
      "/data/app/~~hash/com.example.sample.tunnel-hash/base.apk!/lib/arm64-v8a/libgame.so");
  ASSERT_TRUE(app_dso);
  BinaryKey app_key = builder.Build(app_dso.get());
  EXPECT_EQ(app_key.type, BinaryType::APP);
  EXPECT_EQ(app_key.app_info.package_name, "com.example.sample.tunnel");
  EXPECT_EQ(app_key.app_info.version_code, 100200u);
  EXPECT_EQ(app_key.app_info.abi, "arm64-v8a");
}

#if defined(__ANDROID__)
TEST(BranchListFile, is_profileable_app_uid) {
  MockBinaryKeyBuilder builder;
  builder.SetAppInfoMap({
      {"com.example.app1", AppInfo{10100, true, 1}},
      {"com.example.app2", AppInfo{10101, false, 2}},
  });
  ASSERT_TRUE(builder.IsProfileableAppUid(10100));
  ASSERT_FALSE(builder.IsProfileableAppUid(10101));
  ASSERT_FALSE(builder.IsProfileableAppUid(10102));
  ASSERT_TRUE(builder.IsProfileableAppUid(100000 + 10100));
}
#endif
