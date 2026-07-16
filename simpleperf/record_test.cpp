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

#include <gtest/gtest.h>

#include "ETMDecoder.h"
#include "SPEDecoder.h"
#include "event_attr.h"
#include "event_type.h"
#include "record.h"
#include "record_equal_test.h"
#include "test_util.h"

using namespace simpleperf;

// @CddTest = 6.1/C-0-2
class RecordTest : public ::testing::Test {
 protected:
  virtual void SetUp() {
    const EventType* type = FindEventTypeByName("cpu-clock");
    ASSERT_TRUE(type != nullptr);
    event_attr = CreateDefaultPerfEventAttr(*type);
    event_attr.sample_id_all = 1;
  }

  void CheckRecordMatchBinary(Record& record) {
    std::vector<std::unique_ptr<Record>> records =
        ReadRecordsFromBuffer(event_attr, record.BinaryForTestingOnly(), record.size());
    ASSERT_EQ(1u, records.size());
    CheckRecordEqual(record, *records[0]);
  }

  perf_event_attr event_attr;
};

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, MmapRecordMatchBinary) {
  MmapRecord record(event_attr, true, 1, 2, 0x1000, 0x2000, 0x3000, "MmapRecord", 0);
  CheckRecordMatchBinary(record);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, CommRecordMatchBinary) {
  CommRecord record(event_attr, 1, 2, "CommRecord", 0, 7);
  CheckRecordMatchBinary(record);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecordMatchBinary) {
  event_attr.sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_TID | PERF_SAMPLE_TIME | PERF_SAMPLE_ID |
                           PERF_SAMPLE_CPU | PERF_SAMPLE_PERIOD | PERF_SAMPLE_CALLCHAIN;
  SampleRecord record(event_attr, 1, 2, 3, 4, 5, 6, 7, 8, {}, {8, 9, 10}, {}, 0);
  CheckRecordMatchBinary(record);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecord_exclude_kernel_callchain) {
  SampleRecord r(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {}, {}, {}, 0);
  ASSERT_FALSE(r.ExcludeKernelCallChain());

  event_attr.sample_type |= PERF_SAMPLE_CALLCHAIN;
  SampleRecord r1(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {}, {PERF_CONTEXT_USER, 2}, {}, 0);
  ASSERT_TRUE(r1.ExcludeKernelCallChain());
  ASSERT_EQ(2u, r1.ip_data.ip);
  SampleRecord r2;
  ASSERT_TRUE(
      r2.Parse(event_attr, r1.BinaryForTestingOnly(), r1.BinaryForTestingOnly() + r1.size()));
  ASSERT_EQ(1u, r.ip_data.ip);
  ASSERT_EQ(2u, r2.callchain_data.ip_nr);
  ASSERT_EQ(PERF_CONTEXT_USER, r2.callchain_data.ips[0]);
  ASSERT_EQ(2u, r2.callchain_data.ips[1]);

  SampleRecord r3(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {}, {1, PERF_CONTEXT_USER, 2}, {}, 0);
  ASSERT_TRUE(r3.ExcludeKernelCallChain());
  ASSERT_EQ(2u, r3.ip_data.ip);
  SampleRecord r4;
  ASSERT_TRUE(
      r4.Parse(event_attr, r3.BinaryForTestingOnly(), r3.BinaryForTestingOnly() + r3.size()));
  ASSERT_EQ(2u, r4.ip_data.ip);
  ASSERT_EQ(3u, r4.callchain_data.ip_nr);
  ASSERT_EQ(PERF_CONTEXT_USER, r4.callchain_data.ips[0]);
  ASSERT_EQ(PERF_CONTEXT_USER, r4.callchain_data.ips[1]);
  ASSERT_EQ(2u, r4.callchain_data.ips[2]);

  SampleRecord r5(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {}, {1, 2}, {}, 0);
  ASSERT_FALSE(r5.ExcludeKernelCallChain());
  SampleRecord r6(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {}, {1, 2, PERF_CONTEXT_USER}, {}, 0);
  ASSERT_FALSE(r6.ExcludeKernelCallChain());

  // Process consecutive context values.
  SampleRecord r7(event_attr, 0, 1, 0, 0, 0, 0, 0, 0, {},
                  {1, 2, PERF_CONTEXT_USER, PERF_CONTEXT_USER, 3, 4}, {}, 0);
  r7.header.misc = PERF_RECORD_MISC_KERNEL;
  ASSERT_TRUE(r7.ExcludeKernelCallChain());
  CheckRecordEqual(r7, SampleRecord(event_attr, 0, 3, 0, 0, 0, 0, 0, 0, {},
                                    {PERF_CONTEXT_USER, PERF_CONTEXT_USER, PERF_CONTEXT_USER,
                                     PERF_CONTEXT_USER, 3, 4},
                                    {}, 0));
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecord_ReplaceRegAndStackWithCallChain) {
  event_attr.sample_type |= PERF_SAMPLE_CALLCHAIN;
  std::vector<std::vector<uint64_t>> user_ip_tests = {
      {},                     // no userspace ips, just remove stack and reg fields
      {2},                    // add one userspace ip, no need to allocate new binary
      {2, 3, 4, 5, 6, 7, 8},  // add more userspace ips, may need to allocate new binary
  };
  std::vector<uint64_t> stack_size_tests = {0, 8, 1024};

  for (const auto& user_ips : user_ip_tests) {
    std::vector<uint64_t> ips = {1};
    if (!user_ips.empty()) {
      ips.push_back(PERF_CONTEXT_USER);
      ips.insert(ips.end(), user_ips.begin(), user_ips.end());
    }
    SampleRecord expected(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, ips, {}, 0);
    for (size_t stack_size : stack_size_tests) {
      event_attr.sample_type |= PERF_SAMPLE_REGS_USER | PERF_SAMPLE_STACK_USER;
      SampleRecord r(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, {1}, std::vector<char>(stack_size),
                     10);
      event_attr.sample_type &= ~(PERF_SAMPLE_REGS_USER | PERF_SAMPLE_STACK_USER);
      r.ReplaceRegAndStackWithCallChain(user_ips);
      CheckRecordMatchBinary(r);
      CheckRecordEqual(r, expected);

      // Test a sample with record size > the end of user stack (). See
      // https://lkml.org/lkml/2024/5/28/1224.
      event_attr.sample_type |= PERF_SAMPLE_REGS_USER | PERF_SAMPLE_STACK_USER;
      SampleRecord r2(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, {1}, std::vector<char>(stack_size),
                      10);

      std::vector<char> big_binary(r2.size() + 72, '\0');
      memcpy(big_binary.data(), r2.Binary(), r2.size());
      perf_event_header header;
      memcpy(&header, big_binary.data(), sizeof(perf_event_header));
      header.size = big_binary.size();
      SampleRecord r3;
      ASSERT_TRUE(r3.Parse(event_attr, big_binary.data(), big_binary.data() + big_binary.size()));
      event_attr.sample_type &= ~(PERF_SAMPLE_REGS_USER | PERF_SAMPLE_STACK_USER);
      r3.ReplaceRegAndStackWithCallChain(user_ips);
      CheckRecordMatchBinary(r3);
      CheckRecordEqual(r3, expected);
    }
  }
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecord_UpdateUserCallChain) {
  event_attr.sample_type |= PERF_SAMPLE_CALLCHAIN;
  SampleRecord r(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, {1, PERF_CONTEXT_USER, 2}, {}, 0);
  r.UpdateUserCallChain({3, 4, 5});
  CheckRecordMatchBinary(r);
  SampleRecord expected(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, {1, PERF_CONTEXT_USER, 3, 4, 5}, {},
                        0);
  CheckRecordEqual(r, expected);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecord_AdjustCallChainGeneratedByKernel) {
  event_attr.sample_type |= PERF_SAMPLE_CALLCHAIN | PERF_SAMPLE_REGS_USER | PERF_SAMPLE_STACK_USER;
  SampleRecord r(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {}, {1, 5, 0, PERF_CONTEXT_USER, 6, 0}, {}, 0);
  r.header.misc = PERF_RECORD_MISC_KERNEL;
  r.AdjustCallChainGeneratedByKernel();
  uint64_t adjustValue =
      (GetTargetArch() == ArchType::ARM || GetTargetArch() == ArchType::ARM64) ? 2 : 1;
  SampleRecord expected(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, {},
                        {1, 5 - adjustValue, PERF_CONTEXT_KERNEL, PERF_CONTEXT_USER,
                         6 - adjustValue, PERF_CONTEXT_USER},
                        {}, 0);
  expected.header.misc = PERF_RECORD_MISC_KERNEL;
  CheckRecordEqual(r, expected);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, SampleRecord_PerfSampleReadData) {
  event_attr.sample_type |= PERF_SAMPLE_READ;
  event_attr.read_format =
      PERF_FORMAT_TOTAL_TIME_ENABLED | PERF_FORMAT_TOTAL_TIME_RUNNING | PERF_FORMAT_ID;
  PerfSampleReadType read_data;
  read_data.time_enabled = 1000;
  read_data.time_running = 500;
  read_data.counts = {100};
  read_data.ids = {200};
  SampleRecord r(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, read_data, {}, {}, 0);
  ASSERT_EQ(read_data.time_enabled, r.read_data.time_enabled);
  ASSERT_EQ(read_data.time_running, r.read_data.time_running);
  ASSERT_TRUE(read_data.counts == r.read_data.counts);
  ASSERT_TRUE(read_data.ids == r.read_data.ids);
  CheckRecordMatchBinary(r);
  event_attr.read_format |= PERF_FORMAT_GROUP;
  read_data.counts = {100, 200, 300, 400};
  read_data.ids = {500, 600, 700, 800};
  SampleRecord r2(event_attr, 0, 1, 2, 3, 4, 5, 6, 7, read_data, {}, {}, 0);
  ASSERT_EQ(read_data.time_enabled, r2.read_data.time_enabled);
  ASSERT_EQ(read_data.time_running, r2.read_data.time_running);
  ASSERT_TRUE(read_data.counts == r2.read_data.counts);
  ASSERT_TRUE(read_data.ids == r2.read_data.ids);
  CheckRecordMatchBinary(r2);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, CommRecord) {
  CommRecord r(event_attr, 1, 2, "init_name", 3, 4);
  size_t record_size = r.size();
  std::string new_name = "a_much_longer_name";
  r.SetCommandName(new_name);
  ASSERT_EQ(r.size(), record_size + 8);
  ASSERT_EQ(std::string(r.comm), new_name);
  ASSERT_EQ(r.data->pid, 1u);
  ASSERT_EQ(r.data->tid, 2u);
  ASSERT_EQ(r.sample_id.id_data.id, 3u);
  ASSERT_EQ(r.sample_id.time_data.time, 4u);
  CheckRecordMatchBinary(r);
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, DebugRecord) {
  DebugRecord r(1234, "hello");
  ASSERT_EQ(r.size() % sizeof(uint64_t), 0);
  ASSERT_EQ(r.Timestamp(), 1234);
  ASSERT_STREQ(r.s, "hello");
  CheckRecordMatchBinary(r);
}

TEST_F(RecordTest, SampleRecord_BranchStackOverflow) {
  event_attr.sample_type = PERF_SAMPLE_BRANCH_STACK;
  std::vector<char> binary(Record::header_size() + sizeof(uint64_t) + 8, 0);
  char* p = binary.data();
  perf_event_header header;
  header.type = PERF_RECORD_SAMPLE;
  header.misc = 0;
  header.size = binary.size();
  memcpy(p, &header, sizeof(header));
  p += sizeof(header);
  // stack_nr = 0x8000000000000000
  // stack_nr * sizeof(BranchStackItemType) = 0x8000000000000000 * 24 = 0 (overflow)
  uint64_t stack_nr = 0x8000000000000000ULL;
  memcpy(p, &stack_nr, sizeof(stack_nr));

  SampleRecord r;
  ASSERT_FALSE(r.Parse(event_attr, binary.data(), binary.data() + binary.size()));
}

TEST_F(RecordTest, SampleRecord_StackUserOverflow) {
  event_attr.sample_type = PERF_SAMPLE_STACK_USER;
  std::vector<char> binary(Record::header_size() + sizeof(uint64_t) + 8, 0);
  char* p = binary.data();
  perf_event_header header;
  header.type = PERF_RECORD_SAMPLE;
  header.misc = 0;
  header.size = binary.size();
  memcpy(p, &header, sizeof(header));
  p += sizeof(header);
  // size = UINT64_MAX
  // size + 8 = 7 (overflow)
  uint64_t size = UINT64_MAX;
  memcpy(p, &size, sizeof(size));

  SampleRecord r;
  ASSERT_FALSE(r.Parse(event_attr, binary.data(), binary.data() + binary.size()));
}

// @CddTest = 6.1/C-0-2
TEST_F(RecordTest, ReadRecordFromBuffer_BufferTooSmall) {
  // Create a buffer smaller than perf_event_header (which is 8 bytes).
  char buffer[sizeof(perf_event_header) - 1];

  // Verify that ReadRecordFromBuffer returns nullptr when the buffer is too small,
  // preventing a potential heap-buffer-overflow.
  std::unique_ptr<Record> r = ReadRecordFromBuffer(event_attr, buffer, buffer + sizeof(buffer));
  ASSERT_EQ(r, nullptr);
}

class DummyETMThreadTree : public ETMThreadTree {
 public:
  void DisableThreadExitRecords() override {}
  const ThreadEntry* FindThread(int) override { return nullptr; }
  const MapSet& GetKernelMaps() override { return maps_; }

 private:
  MapSet maps_;
};

TEST(record, AuxTraceInfoRecord_DuplicateTraceId) {
  size_t header_size = sizeof(perf_event_header);
  size_t data_type_size = 32;   // sizeof(AuxTraceInfoRecord::DataType) without info array
  size_t info_block_size = 80;  // nrtrcparams(7) + 3 = 10 uint64_t
  size_t total_size = header_size + data_type_size + 2 * info_block_size;

  std::vector<char> buffer(total_size, 0);

  char* p = buffer.data();

  perf_event_header* header = reinterpret_cast<perf_event_header*>(p);
  header->type = PERF_RECORD_AUXTRACE_INFO;
  header->misc = 0;
  header->size = total_size;
  p += header_size;

  *reinterpret_cast<uint32_t*>(p + 0) = AuxTraceInfoRecord::AUX_TYPE_ETM;
  *reinterpret_cast<uint32_t*>(p + 4) = 0;
  *reinterpret_cast<uint64_t*>(p + 8) = 1;   // version
  *reinterpret_cast<uint32_t*>(p + 16) = 2;  // nr_cpu
  *reinterpret_cast<uint32_t*>(p + 20) = 0;  // pmu_type
  *reinterpret_cast<uint64_t*>(p + 24) = 0;  // snapshot
  p += data_type_size;

  AuxTraceInfoRecord::ETM4Info<0>* etm1 = reinterpret_cast<AuxTraceInfoRecord::ETM4Info<0>*>(p);
  etm1->magic = AuxTraceInfoRecord::MAGIC_ETM4;
  etm1->cpu = 0;
  etm1->nrtrcparams = 7;
  etm1->trctraceidr = 10;  // trace id 10
  p += info_block_size;

  AuxTraceInfoRecord::ETM4Info<0>* etm2 = reinterpret_cast<AuxTraceInfoRecord::ETM4Info<0>*>(p);
  etm2->magic = AuxTraceInfoRecord::MAGIC_ETM4;
  etm2->cpu = 1;
  etm2->nrtrcparams = 7;
  etm2->trctraceidr = 10;  // trace id 10 (duplicate!)
  p += info_block_size;

  AuxTraceInfoRecord record;
  perf_event_attr attr;
  ASSERT_TRUE(record.Parse(attr, buffer.data(), buffer.data() + total_size));

  DummyETMThreadTree thread_tree;
  std::unique_ptr<ETMDecoder> decoder = ETMDecoder::Create(record, thread_tree);

  ASSERT_EQ(decoder, nullptr);
}

TEST_F(RecordTest, SpeSampleRecordCheck) {
  SampleRecord r;
  ASSERT_FALSE(r.IsSpeSampleRecord());
  SpeSampleRecord spe_r;
  ASSERT_TRUE(spe_r.IsSpeSampleRecord());
}

TEST_F(RecordTest, SPEDecoderDump) {
  auto decoder = SPEDecoder::Create();
  ASSERT_NE(decoder, nullptr);

  uint8_t data[] = {0x42, 0x02, 0x01};
  CaptureStdout capture;
  ASSERT_TRUE(capture.Start());
  ASSERT_TRUE(decoder->DumpData(data, sizeof(data), 0));
  std::string output = capture.Finish();
  ASSERT_NE(output.find("SPE data for cpu 0:"), std::string::npos);
  ASSERT_NE(output.find("[42 02] EVENTS: 0x2 (Architecturally retired)"), std::string::npos);
  ASSERT_NE(output.find("[01] END"), std::string::npos);
}
