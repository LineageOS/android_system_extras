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

#include <android-base/file.h>
#include <android-base/test_utils.h>
#include <gtest/gtest.h>

#include "BranchListFile.h"
#include "cmd_inject_impl.h"
#include "command.h"
#include "get_test_data.h"
#include "test_util.h"
#include "utils/file_io_utils.h"

using namespace simpleperf;

static std::unique_ptr<Command> InjectCmd() {
  return CreateCommandInstance("inject");
}

static bool RunInjectCmd(std::vector<std::string>&& args) {
  bool has_input = std::find(args.begin(), args.end(), "-i") != args.end();
  if (!has_input) {
    args.insert(args.end(), {"-i", GetTestData(PERF_DATA_ETM_TEST_LOOP)});
  }
  args.insert(args.end(), {"--symdir", GetTestDataDir() + "etm"});
  return InjectCmd()->Run(args);
}

static bool RunInjectCmd(std::vector<std::string>&& args, std::string* output) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  args.insert(args.end(), {"-o", tmpfile.path});
  if (!RunInjectCmd(std::move(args))) {
    return false;
  }
  if (output != nullptr) {
    return android::base::ReadFileToString(tmpfile.path, output);
  }
  return true;
}

static void CheckMatchingExpectedData(const std::string& name, std::string& data) {
  std::string expected_data;
  ASSERT_TRUE(android::base::ReadFileToString(
      GetTestData(std::string("etm") + OS_PATH_SEPARATOR + name), &expected_data));
  data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());
  ASSERT_EQ(data, expected_data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, smoke) {
  std::string data;
  ASSERT_TRUE(RunInjectCmd({}, &data));
  // Test that we can find instr range in etm_test_loop binary.
  ASSERT_NE(data.find("etm_test_loop"), std::string::npos);
  CheckMatchingExpectedData("perf_inject.data", data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, binary_option) {
  // Test that data for etm_test_loop is generated when selected by --binary.
  std::string data;
  ASSERT_TRUE(RunInjectCmd({"--binary", "etm_test_loop"}, &data));
  ASSERT_NE(data.find("etm_test_loop"), std::string::npos);

  // Test that data for etm_test_loop is generated when selected by regex.
  ASSERT_TRUE(RunInjectCmd({"--binary", "etm_t.*_loop"}, &data));
  ASSERT_NE(data.find("etm_test_loop"), std::string::npos);

  // Test that data for etm_test_loop isn't generated when not selected by --binary.
  ASSERT_TRUE(RunInjectCmd({"--binary", "no_etm_test_loop"}, &data));
  ASSERT_EQ(data.find("etm_test_loop"), std::string::npos);

  // Test that data for etm_test_loop isn't generated when not selected by regex.
  ASSERT_TRUE(RunInjectCmd({"--binary", "no_etm_test_.*"}, &data));
  ASSERT_EQ(data.find("etm_test_loop"), std::string::npos);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, exclude_perf_option) {
  ASSERT_TRUE(RunInjectCmd({"--exclude-perf"}, nullptr));
}

#if defined(__ANDROID__)
// @CddTest = 6.1/C-0-2
TEST(cmd_inject, only_profileable_app_option) {
  ASSERT_TRUE(RunInjectCmd({"--only-profileable-app"}, nullptr));
}
#endif

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, output_option) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "autofdo", "-o", tmpfile.path}));
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-o", tmpfile.path}));
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile.path, "--output", "autofdo"}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject.data", autofdo_data);
  std::string bolt_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile.path, "--output", "bolt"}, &bolt_data));
  CheckMatchingExpectedData("perf_inject_bolt.data", bolt_data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, compress_option) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-z", "-o", tmpfile.path}));
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile.path, "--output", "autofdo"}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject.data", autofdo_data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, skip_empty_output_file) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd(
      {"--binary", "not_exist_binary", "--output", "branch-list", "-o", tmpfile.path}));
  // The empty output file should not be produced.
  ASSERT_FALSE(IsRegularFile(tmpfile.path));
  tmpfile.DoNotRemove();
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, inject_kernel_module_data) {
  const std::string recording_file =
      GetTestData(std::string("etm") + OS_PATH_SEPARATOR + "perf_kernel_module_zram.data");

  // Inject directly to autofdo format.
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", recording_file}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject_kernel_module_zram.data", autofdo_data);

  // Inject through ETM branch list. We have the kernel module file when converting to ETM branch
  // list. The output file via ETM branch list is slightly different from the one not via branch
  // list conversion, because of how we handle branch_to_addr.
  TemporaryFile branch_list_file;
  close(branch_list_file.release());
  // Run inject cmd without symdir, to make sure we don't have kernel module file in this step.
  ASSERT_TRUE(InjectCmd()->Run(
      {"-i", recording_file, "-o", branch_list_file.path, "--output", "branch-list"}));
  ASSERT_TRUE(RunInjectCmd({"-i", branch_list_file.path}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject_kernel_module_zram_via_branch_list.data", autofdo_data);

  // Inject through ETM branch list. We don't have the kernel module file when converting to ETM
  // branch list.
  ASSERT_TRUE(
      RunInjectCmd({"-i", recording_file, "-o", branch_list_file.path, "--output", "branch-list"}));
  ASSERT_TRUE(RunInjectCmd({"-i", branch_list_file.path}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject_kernel_module_zram_via_branch_list.data", autofdo_data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, unformatted_trace) {
  std::string data;
  std::string perf_with_unformatted_trace =
      GetTestData(std::string("etm") + OS_PATH_SEPARATOR + "perf_with_unformatted_trace.data");
  ASSERT_TRUE(RunInjectCmd({"-i", perf_with_unformatted_trace}, &data));
  // Test that we can find instr range in etm_test_loop binary.
  ASSERT_NE(data.find("etm_test_loop"), std::string::npos);
  CheckMatchingExpectedData("perf_inject.data", data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, multiple_input_files) {
  std::string data;
  std::string perf_data = GetTestData(PERF_DATA_ETM_TEST_LOOP);
  std::string perf_with_unformatted_trace =
      GetTestData(std::string("etm") + OS_PATH_SEPARATOR + "perf_with_unformatted_trace.data");

  // Test input files separated by comma.
  ASSERT_TRUE(RunInjectCmd({"-i", perf_with_unformatted_trace + "," + perf_data}, &data));
  ASSERT_NE(data.find("106c->1074:200"), std::string::npos);

  // Test input files from different -i options.
  ASSERT_TRUE(RunInjectCmd({"-i", perf_with_unformatted_trace, "-i", perf_data}, &data));
  ASSERT_NE(data.find("106c->1074:200"), std::string::npos);

  // Test input files provided by input_file_list.
  TemporaryFile tmpfile;
  std::string input_file_list = perf_data + "\n" + perf_with_unformatted_trace + "\n";
  ASSERT_TRUE(android::base::WriteStringToFd(input_file_list, tmpfile.fd));
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"-i", std::string("@") + tmpfile.path}, &data));
  ASSERT_NE(data.find("106c->1074:200"), std::string::npos);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, merge_branch_list_files) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-o", tmpfile.path}));
  TemporaryFile tmpfile2;
  close(tmpfile2.release());
  ASSERT_TRUE(RunInjectCmd({"-i", std::string(tmpfile.path) + "," + tmpfile.path, "--output",
                            "branch-list", "-o", tmpfile2.path}));
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile2.path, "--output", "autofdo"}, &autofdo_data));
  ASSERT_NE(autofdo_data.find("106c->1074:200"), std::string::npos);

  // Accept invalid branch list files.
  TemporaryFile tmpfile3;
  close(tmpfile3.release());
  ASSERT_TRUE(android::base::WriteStringToFile("bad content", tmpfile3.path));
  ASSERT_TRUE(RunInjectCmd({"-i", std::string(tmpfile.path) + "," + tmpfile3.path, "--output",
                            "branch-list", "-o", tmpfile2.path}));
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, merge_mismatched_branch_list_files) {
  // Create file 1 with FILE_VADDR ETM data.
  TemporaryFile tmpfile1;
  close(tmpfile1.release());
  {
    auto writer = BranchListProtoWriter::CreateForFile(tmpfile1.path, false);
    ASSERT_TRUE(writer);
    ETMBinaryMap etm_data;
    BinaryKey key("binary1", BuildId("12345678"));
    ETMBinary binary;
    binary.dso_type = DSO_ELF_FILE;
    const ETMBranch* branch = binary.GetBranch(std::vector<bool>{true});
    binary.branch_map[0x1000][branch] = 1;
    etm_data[key] = std::move(binary);
    ASSERT_TRUE(writer->Write(
        NativeBranchProfile::FromETMBinaryMap(std::move(etm_data), AddrType::FILE_VADDR)));
  }

  // Create file 2 with FILE_OFFSET ETM data.
  TemporaryFile tmpfile2;
  close(tmpfile2.release());
  {
    auto writer = BranchListProtoWriter::CreateForFile(tmpfile2.path, false);
    ASSERT_TRUE(writer);
    ETMBinaryMap etm_data;
    BinaryKey key("binary2", BuildId("87654321"));
    ETMBinary binary;
    binary.dso_type = DSO_ELF_FILE;
    const ETMBranch* branch = binary.GetBranch(std::vector<bool>{true});
    binary.branch_map[0x2000][branch] = 1;
    etm_data[key] = std::move(binary);
    ASSERT_TRUE(writer->Write(
        NativeBranchProfile::FromETMBinaryMap(std::move(etm_data), AddrType::FILE_OFFSET)));
  }

  // Merge them. It should succeed (non-fatal) but one of them should be dropped.
  // Force jobs=1 to make it deterministic (tmpfile1 merged, tmpfile2 dropped).
  TemporaryFile output_file;
  close(output_file.release());
  ASSERT_TRUE(RunInjectCmd({"-i", std::string(tmpfile1.path) + "," + tmpfile2.path, "--output",
                            "branch-list", "-o", output_file.path, "-j", "1"}));

  // Read back and verify.
  auto reader = BranchListProtoReader::CreateForFile(output_file.path);
  ASSERT_TRUE(reader);
  NativeBranchProfile profile;
  ASSERT_TRUE(reader->Read(profile));

  bool has_binary1 = profile.etm_data.count(BinaryKey("binary1", BuildId("12345678"))) > 0;
  bool has_binary2 = profile.etm_data.count(BinaryKey("binary2", BuildId("87654321"))) > 0;

  ASSERT_TRUE(has_binary1);
  ASSERT_FALSE(has_binary2);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, merge_mismatched_lbr_branch_list_files) {
  // Create file 1 with FILE_VADDR LBR data.
  TemporaryFile tmpfile1;
  close(tmpfile1.release());
  {
    auto writer = BranchListProtoWriter::CreateForFile(tmpfile1.path, false);
    ASSERT_TRUE(writer);
    LBRData lbr_data;
    lbr_data.binaries.emplace_back(BinaryKey("binary1", BuildId("12345678")));
    lbr_data.samples.push_back({1, 0x1000, {}});
    ASSERT_TRUE(
        writer->Write(NativeBranchProfile::FromLBRData(std::move(lbr_data), AddrType::FILE_VADDR)));
  }

  // Create file 2 with FILE_OFFSET LBR data.
  TemporaryFile tmpfile2;
  close(tmpfile2.release());
  {
    auto writer = BranchListProtoWriter::CreateForFile(tmpfile2.path, false);
    ASSERT_TRUE(writer);
    LBRData lbr_data;
    lbr_data.binaries.emplace_back(BinaryKey("binary2", BuildId("87654321")));
    lbr_data.samples.push_back({1, 0x2000, {}});
    ASSERT_TRUE(writer->Write(
        NativeBranchProfile::FromLBRData(std::move(lbr_data), AddrType::FILE_OFFSET)));
  }

  // Merge them. It should succeed (non-fatal) but one of them should be dropped.
  // Force jobs=1 to make it deterministic (tmpfile1 merged, tmpfile2 dropped).
  TemporaryFile output_file;
  close(output_file.release());
  ASSERT_TRUE(RunInjectCmd({"-i", std::string(tmpfile1.path) + "," + tmpfile2.path, "--output",
                            "branch-list", "-o", output_file.path, "-j", "1"}));

  // Read back and verify.
  auto reader = BranchListProtoReader::CreateForFile(output_file.path);
  ASSERT_TRUE(reader);
  NativeBranchProfile profile;
  ASSERT_TRUE(reader->Read(profile));

  auto it1 = std::find(profile.lbr_data.binaries.begin(), profile.lbr_data.binaries.end(),
                       BinaryKey("binary1", BuildId("12345678")));
  auto it2 = std::find(profile.lbr_data.binaries.begin(), profile.lbr_data.binaries.end(),
                       BinaryKey("binary2", BuildId("87654321")));

  ASSERT_NE(it1, profile.lbr_data.binaries.end());
  ASSERT_EQ(it2, profile.lbr_data.binaries.end());
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, report_warning_when_overflow) {
  android::base::CapturedStderr capture;
  std::vector<std::unique_ptr<TemporaryFile>> branch_list_files;
  std::vector<std::unique_ptr<TemporaryFile>> input_files;

  branch_list_files.emplace_back(new TemporaryFile);
  close(branch_list_files.back()->release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-o", branch_list_files.back()->path}));
  for (size_t i = 1; i <= 7; i++) {
    // Create input file list, repeating branch list file for 1000 times.
    std::string s;
    for (size_t j = 0; j < 1000; j++) {
      s += std::string(branch_list_files.back()->path) + "\n";
    }
    input_files.emplace_back(new TemporaryFile);
    ASSERT_TRUE(android::base::WriteStringToFd(s, input_files.back()->fd));
    close(input_files.back()->release());

    // Merge branch list files.
    branch_list_files.emplace_back(new TemporaryFile);
    close(branch_list_files.back()->release());
    ASSERT_TRUE(
        RunInjectCmd({"--output", "branch-list", "-i", std::string("@") + input_files.back()->path,
                      "-o", branch_list_files.back()->path}));
  }
  capture.Stop();
  const std::string WARNING_MSG = "Branch count overflow happened.";
  ASSERT_NE(capture.str().find(WARNING_MSG), std::string::npos);

  // Warning also happens when converting branch lists to AutoFDO format.
  capture.Reset();
  capture.Start();
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", branch_list_files.back()->path}, &autofdo_data));
  capture.Stop();
  ASSERT_NE(capture.str().find(WARNING_MSG), std::string::npos);
  ASSERT_NE(autofdo_data.find("106c->1074:18446744073709551615"), std::string::npos);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, accept_missing_aux_data) {
  // Recorded with "-e cs-etm:u --user-buffer-size 64k sleep 1".
  std::string perf_data = GetTestData("etm/perf_with_missing_aux_data.data");
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-i", perf_data, "-o", tmpfile.path}));
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, read_lbr_data) {
  // Convert perf.data to AutoFDO text format.
  auto get_autofdo_data = [&](std::vector<std::string>&& args, std::string* data) {
    args.insert(args.end(), {"--symdir", GetTestDataDir() + "lbr", "--allow-mismatched-build-id"});
    return RunInjectCmd(std::move(args), data);
  };

  const std::string perf_data_path = GetTestData("lbr/perf_lbr.data");
  std::string data;
  ASSERT_TRUE(get_autofdo_data({"-i", perf_data_path}, &data));
  data.erase(std::remove(data.begin(), data.end(), '\r'), data.end());

  std::string expected_data;
  ASSERT_TRUE(android::base::ReadFileToString(
      GetTestData(std::string("lbr") + OS_PATH_SEPARATOR + "inject_lbr.data"), &expected_data));
  ASSERT_EQ(data, expected_data);

  // Convert perf.data to branch_list.proto format.
  // Then convert branch_list.proto format to AutoFDO text format.
  TemporaryFile branch_list_file;
  close(branch_list_file.release());
  ASSERT_TRUE(
      RunInjectCmd({"-i", perf_data_path, "--output", "branch-list", "-o", branch_list_file.path}));
  ASSERT_TRUE(get_autofdo_data({"-i", branch_list_file.path}, &data));
  ASSERT_EQ(data, expected_data);

  // Test binary filter on LBR data.
  ASSERT_TRUE(get_autofdo_data({"-i", perf_data_path, "--binary", "no_lbr_test_loop"}, &data));
  ASSERT_EQ(data.find("lbr_test_loop"), data.npos);

  // Test binary filter on branch list file.
  ASSERT_TRUE(
      get_autofdo_data({"-i", branch_list_file.path, "--binary", "no_lbr_test_loop"}, &data));
  ASSERT_EQ(data.find("lbr_test_loop"), data.npos);

  // Test multiple input files.
  ASSERT_TRUE(get_autofdo_data(
      {
          "-i",
          std::string(branch_list_file.path) + "," + branch_list_file.path,
      },
      &data));
  ASSERT_NE(data.find("94d->940:706"), data.npos);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, inject_small_binary) {
  // etm_test_loop_small, a binary compiled with
  // "-Wl,-z,noseparate-code", where the file is smaller than its text
  // section mapped into memory.
  std::string data;
  std::string perf_data = GetTestData("etm/perf_for_small_binary.data");
  ASSERT_TRUE(RunInjectCmd({"-i", perf_data}, &data));
  CheckMatchingExpectedData("perf_inject_small.data", data);

  ASSERT_TRUE(RunInjectCmd({"-i", perf_data, "--output", "bolt"}, &data));
  CheckMatchingExpectedData("perf_inject_small_bolt.data", data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, j_option) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-o", tmpfile.path}));
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd(
      {"-i", std::string(tmpfile.path) + "," + tmpfile.path, "--output", "autofdo", "-j", "1"},
      &autofdo_data));
  ASSERT_NE(autofdo_data.find("106c->1074:200"), std::string::npos);

  ASSERT_TRUE(RunInjectCmd(
      {"-i", std::string(tmpfile.path) + "," + tmpfile.path, "--output", "autofdo", "-j", "2"},
      &autofdo_data));
  ASSERT_NE(autofdo_data.find("106c->1074:200"), std::string::npos);

  // Invalid job count.
  ASSERT_FALSE(RunInjectCmd(
      {"-i", std::string(tmpfile.path) + "," + tmpfile.path, "--output", "autofdo", "-j", "0"},
      &autofdo_data));
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, exclude_process_name_option) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd(
      {"--output", "branch-list", "--exclude-process-name", "etm_test_loop", "-o", tmpfile.path}));
  struct stat st;
  ASSERT_EQ(stat(tmpfile.path, &st), -1);
  ASSERT_EQ(errno, ENOENT);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, check_missing_aux_data) {
  // Inject a malformed perf.data where an aux record's offset was changed to
  // point outside the file. It should report warnings and generate an empty file.
  android::base::ScopedLogSeverity severity(android::base::INFO);
  android::base::CapturedStderr capture;
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"-i", GetTestData("etm/perf_etm_wrong_aux.data"), "-o", tmpfile.path}));
  capture.Stop();
  const std::string INFO_MSG = "aux data is missing";
  ASSERT_NE(capture.str().find(INFO_MSG), std::string::npos);
  std::string data;
  ASSERT_TRUE(android::base::ReadFileToString(tmpfile.path, &data));
  ASSERT_TRUE(data.empty());

  // Inject a compressed perf.data which has no missing aux data. It should report no warnings
  // and generate a non empty file.
  capture.Reset();
  capture.Start();
  ASSERT_TRUE(
      RunInjectCmd({"-i", GetTestData("etm/perf_etm_compressed.data"), "-o", tmpfile.path}));
  capture.Stop();
  ASSERT_EQ(capture.str().find(INFO_MSG), std::string::npos);
  ASSERT_TRUE(android::base::ReadFileToString(tmpfile.path, &data));
  ASSERT_FALSE(data.empty());
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, perf_data_with_decode_etm_option) {
  // Test reading perf.data generated with --decode-etm.
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-i",
                            GetTestData("etm/perf_etm_with_decode_etm.data"), "-o", tmpfile.path}));
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile.path, "--output", "autofdo"}, &autofdo_data));
  CheckMatchingExpectedData("perf_inject.data", autofdo_data);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, allow_missing_expected_build_id_in_branch_list) {
  TemporaryFile tmpfile;
  close(tmpfile.release());
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "-o", tmpfile.path}));

  // Read back branch list profile and clear build id in BinaryKey.
  NativeBranchProfile profile;
  auto reader = BranchListProtoReader::CreateForFile(tmpfile.path);
  ASSERT_TRUE(reader && reader->Read(profile));
  reader.reset();
  ASSERT_FALSE(profile.etm_data.empty());

  ETMBinaryMap new_etm_data;
  for (auto& [key, binary] : profile.etm_data) {
    BinaryKey new_key = key;
    new_key.build_id = BuildId();
    new_etm_data.emplace(std::move(new_key), std::move(binary));
  }
  profile.etm_data = std::move(new_etm_data);

  TemporaryFile tmpfile2;
  close(tmpfile2.release());
  auto writer = BranchListProtoWriter::CreateForFile(tmpfile2.path, false);
  ASSERT_TRUE(writer && writer->Write(profile));
  writer.reset();

  // Verify that converting branch list without build ids succeeds using debug binaries in symdir
  // without needing --allow-mismatched-build-id.
  std::string autofdo_data;
  ASSERT_TRUE(RunInjectCmd({"-i", tmpfile2.path, "--output", "autofdo"}, &autofdo_data));
  ASSERT_NE(autofdo_data.find("100c-1050:1\n1054-106c:1\n"), std::string::npos);
  ASSERT_NE(autofdo_data.find("// build_id: 0x0000000000000000000000000000000000000000\n"),
            std::string::npos);
  ASSERT_NE(autofdo_data.find("// /data/local/tmp/etm_test_loop\n"), std::string::npos);
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, add_version_code_option) {
  ASSERT_TRUE(RunInjectCmd({"--output", "branch-list", "--add-version-code"}, nullptr));
}

// @CddTest = 6.1/C-0-2
TEST(cmd_inject, process_filter) {
  ThreadTree thread_tree;
  thread_tree.SetThreadName(200, 200, "foo_proc");

  ProcessFilter filter(thread_tree);

  filter.ExcludeProcess({100, 103, 104});

  std::vector<std::unique_ptr<RegEx>> regexes;
  regexes.emplace_back(RegEx::Create("foo"));
  filter.ExcludeProcessNames(regexes);

  ASSERT_TRUE(filter.ShouldExcludePid(100));
  ASSERT_TRUE(filter.ShouldExcludePid(200));
  ASSERT_FALSE(filter.ShouldExcludePid(101));
  ASSERT_FALSE(filter.ShouldExcludePid(102));
  ASSERT_TRUE(filter.ShouldExcludePid(103));
  ASSERT_TRUE(filter.ShouldExcludePid(104));
}
