#!/usr/bin/env python3
#
# Copyright (C) 2021 The Android Open Source Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from typing import Dict, List, Optional, Set

from simpleperf_report_lib import (
    CallChainStructure,
    ProtoCallChain,
    ProtoFileReportLib,
    ProtoSample,
    ReportLib,
    SampleStruct,
    SymbolStruct,
)
import etm_types as etm
from simpleperf_utils import get_host_binary_path, ReadElf
from test.test_utils import TestBase, TestHelper, run_unit_tests


class TestReportLib(TestBase):
    def setUp(self):
        super(TestReportLib, self).setUp()
        self.report_lib = ReportLib()

    def tearDown(self):
        self.report_lib.Close()
        super(TestReportLib, self).tearDown()

    def test_build_id(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_symbols.data'))
        build_id = self.report_lib.GetBuildIdForPath('/data/t2')
        self.assertEqual(build_id, '0x70f1fe24500fc8b0d9eb477199ca1ca21acca4de')

    def test_symbol(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_symbols.data'))
        found_func2 = False
        while self.report_lib.GetNextSample():
            symbol = self.report_lib.GetSymbolOfCurrentSample()
            if symbol.symbol_name == 'func2(int, int)':
                found_func2 = True
                self.assertEqual(symbol.symbol_addr, 0x4004ed)
                self.assertEqual(symbol.symbol_len, 0x14)
        self.assertTrue(found_func2)

    def test_sample(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_symbols.data'))
        found_sample = False
        while self.report_lib.GetNextSample():
            sample = self.report_lib.GetCurrentSample()
            if sample.ip == 0x4004ff and sample.time == 7637889424953:
                found_sample = True
                self.assertEqual(sample.pid, 15926)
                self.assertEqual(sample.tid, 15926)
                self.assertEqual(sample.thread_comm, 't2')
                self.assertEqual(sample.cpu, 5)
                self.assertEqual(sample.period, 694614)
                event = self.report_lib.GetEventOfCurrentSample()
                self.assertEqual(event.name, 'cpu-cycles')
                callchain = self.report_lib.GetCallChainOfCurrentSample()
                self.assertEqual(callchain.nr, 0)
        self.assertTrue(found_sample)

    def test_meta_info(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
        meta_info = self.report_lib.MetaInfo()
        self.assertTrue("simpleperf_version" in meta_info)
        self.assertEqual(meta_info["system_wide_collection"], "false")
        self.assertEqual(meta_info["trace_offcpu"], "true")
        self.assertEqual(meta_info["event_type_info"], "cpu-clock,1,0\nsched:sched_switch,2,91")
        self.assertTrue("product_props" in meta_info)

    def test_event_name_from_meta_info(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_tracepoint_event.data'))
        event_names = set()
        while self.report_lib.GetNextSample():
            event_names.add(self.report_lib.GetEventOfCurrentSample().name)
        self.assertTrue('sched:sched_switch' in event_names)
        self.assertTrue('cpu-cycles' in event_names)

    def test_record_cmd(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
        self.assertEqual(self.report_lib.GetRecordCmd(),
                         '/data/user/0/com.google.samples.apps.sunflower/simpleperf record ' +
                         '--app com.google.samples.apps.sunflower --add-meta-info ' +
                         'app_type=debuggable --in-app --tracepoint-events ' +
                         '/data/local/tmp/tracepoint_events --out-fd 3 --stop-signal-fd 4 -g ' +
                         '--size-limit 500k --trace-offcpu -e cpu-clock:u')

    def test_offcpu(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
        total_period = 0
        sleep_function_period = 0
        sleep_function_name = "__epoll_pwait"
        while self.report_lib.GetNextSample():
            sample = self.report_lib.GetCurrentSample()
            total_period += sample.period
            if self.report_lib.GetSymbolOfCurrentSample().symbol_name == sleep_function_name:
                sleep_function_period += sample.period
                continue
            callchain = self.report_lib.GetCallChainOfCurrentSample()
            for i in range(callchain.nr):
                if callchain.entries[i].symbol.symbol_name == sleep_function_name:
                    sleep_function_period += sample.period
                    break
            self.assertEqual(self.report_lib.GetEventOfCurrentSample().name, 'cpu-clock:u')
        sleep_percentage = float(sleep_function_period) / total_period
        self.assertGreater(sleep_percentage, 0.30)

    def test_show_art_frames(self):
        def has_art_frame(report_lib):
            report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_interpreter_frames.data'))
            result = False
            while report_lib.GetNextSample():
                callchain = report_lib.GetCallChainOfCurrentSample()
                for i in range(callchain.nr):
                    if callchain.entries[i].symbol.symbol_name == 'artMterpAsmInstructionStart':
                        result = True
                        break
            report_lib.Close()
            return result

        report_lib = ReportLib()
        self.assertFalse(has_art_frame(report_lib))
        report_lib = ReportLib()
        report_lib.ShowArtFrames(False)
        self.assertFalse(has_art_frame(report_lib))
        report_lib = ReportLib()
        report_lib.ShowArtFrames(True)
        self.assertTrue(has_art_frame(report_lib))

    def test_remove_method(self):
        def get_methods(report_lib) -> Set[str]:
            methods = set()
            report_lib.SetRecordFile(TestHelper.testdata_path('perf_display_bitmaps.data'))
            while True:
                sample = report_lib.GetNextSample()
                if not sample:
                    break
                methods.add(report_lib.GetSymbolOfCurrentSample().symbol_name)
                callchain = report_lib.GetCallChainOfCurrentSample()
                for i in range(callchain.nr):
                    methods.add(callchain.entries[i].symbol.symbol_name)
            report_lib.Close()
            return methods

        report_lib = ReportLib()
        report_lib.RemoveMethod('android.view')
        methods = get_methods(report_lib)
        self.assertFalse(any('android.view' in method for method in methods))
        self.assertTrue(any('android.widget' in method for method in methods))

    def test_merge_java_methods(self):
        def parse_dso_names(report_lib):
            dso_names = set()
            report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_interpreter_frames.data'))
            while report_lib.GetNextSample():
                dso_names.add(report_lib.GetSymbolOfCurrentSample().dso_name)
                callchain = report_lib.GetCallChainOfCurrentSample()
                for i in range(callchain.nr):
                    dso_names.add(callchain.entries[i].symbol.dso_name)
            report_lib.Close()
            has_jit_symfiles = any('TemporaryFile-' in name for name in dso_names)
            has_jit_cache = '[JIT cache]' in dso_names
            return has_jit_symfiles, has_jit_cache

        report_lib = ReportLib()
        self.assertEqual(parse_dso_names(report_lib), (False, True))

        report_lib = ReportLib()
        report_lib.MergeJavaMethods(True)
        self.assertEqual(parse_dso_names(report_lib), (False, True))

        report_lib = ReportLib()
        report_lib.MergeJavaMethods(False)
        self.assertEqual(parse_dso_names(report_lib), (True, False))

    def test_jited_java_methods(self):
        report_lib = ReportLib()
        report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_jit_symbol.data'))
        has_jit_cache = False
        while report_lib.GetNextSample():
            if report_lib.GetSymbolOfCurrentSample().dso_name == '[JIT app cache]':
                has_jit_cache = True
            callchain = report_lib.GetCallChainOfCurrentSample()
            for i in range(callchain.nr):
                if callchain.entries[i].symbol.dso_name == '[JIT app cache]':
                    has_jit_cache = True
        report_lib.Close()
        self.assertTrue(has_jit_cache)

    def test_tracing_data(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_tracepoint_event.data'))
        has_tracing_data = False
        while self.report_lib.GetNextSample():
            event = self.report_lib.GetEventOfCurrentSample()
            tracing_data = self.report_lib.GetTracingDataOfCurrentSample()
            if event.name == 'sched:sched_switch':
                self.assertIsNotNone(tracing_data)
                self.assertIn('prev_pid', tracing_data)
                self.assertIn('next_comm', tracing_data)
                if tracing_data['prev_pid'] == 9896 and tracing_data['next_comm'] == 'swapper/4':
                    has_tracing_data = True
            else:
                self.assertIsNone(tracing_data)
        self.assertTrue(has_tracing_data)

    def test_dynamic_field_in_tracing_data(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path(
            'perf_with_tracepoint_event_dynamic_field.data'))
        has_dynamic_field = False
        while self.report_lib.GetNextSample():
            event = self.report_lib.GetEventOfCurrentSample()
            tracing_data = self.report_lib.GetTracingDataOfCurrentSample()
            if event.name == 'kprobes:myopen':
                self.assertIsNotNone(tracing_data)
                self.assertIn('name', tracing_data)
                if tracing_data['name'] == '/sys/kernel/debug/tracing/events/kprobes/myopen/format':
                    has_dynamic_field = True
            else:
                self.assertIsNone(tracing_data)
        self.assertTrue(has_dynamic_field)

    def test_add_proguard_mapping_file(self):
        with self.assertRaises(ValueError):
            self.report_lib.AddProguardMappingFile('non_exist_file')
        proguard_mapping_file = TestHelper.testdata_path('proguard_mapping.txt')
        self.report_lib.AddProguardMappingFile(proguard_mapping_file)

    def test_set_trace_offcpu_mode(self):
        # GetSupportedTraceOffCpuModes() before SetRecordFile() triggers RuntimeError.
        with self.assertRaises(RuntimeError):
            self.report_lib.GetSupportedTraceOffCpuModes()
        # SetTraceOffCpuModes() before SetRecordFile() triggers RuntimeError.
        with self.assertRaises(RuntimeError):
            self.report_lib.SetTraceOffCpuMode('on-cpu')

        mode_dict = {
            'on-cpu': {
                'cpu-clock:u': (208, 52000000),
                'sched:sched_switch': (0, 0),
            },
            'off-cpu': {
                'cpu-clock:u': (0, 0),
                'sched:sched_switch': (91, 344124304),
            },
            'on-off-cpu': {
                'cpu-clock:u': (208, 52000000),
                'sched:sched_switch': (91, 344124304),
            },
            'mixed-on-off-cpu': {
                'cpu-clock:u': (299, 396124304),
                'sched:sched_switch': (0, 0),
            },
        }

        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
        self.assertEqual(set(self.report_lib.GetSupportedTraceOffCpuModes()), set(mode_dict.keys()))
        for mode, expected_values in mode_dict.items():
            self.report_lib.Close()
            self.report_lib = ReportLib()
            self.report_lib.SetRecordFile(
                TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
            self.report_lib.SetTraceOffCpuMode(mode)

            cpu_clock_period = 0
            cpu_clock_samples = 0
            sched_switch_period = 0
            sched_switch_samples = 0
            while self.report_lib.GetNextSample():
                sample = self.report_lib.GetCurrentSample()
                event = self.report_lib.GetEventOfCurrentSample()
                if event.name == 'cpu-clock:u':
                    cpu_clock_period += sample.period
                    cpu_clock_samples += 1
                else:
                    self.assertEqual(event.name, 'sched:sched_switch')
                    sched_switch_period += sample.period
                    sched_switch_samples += 1
            self.assertEqual(cpu_clock_samples, expected_values['cpu-clock:u'][0])
            self.assertEqual(cpu_clock_period, expected_values['cpu-clock:u'][1])
            self.assertEqual(sched_switch_samples, expected_values['sched:sched_switch'][0])
            self.assertEqual(sched_switch_period, expected_values['sched:sched_switch'][1])

        # Check trace-offcpu modes on a profile not recorded with --trace-offcpu.
        self.report_lib.Close()
        self.report_lib = ReportLib()
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf.data'))
        self.assertEqual(self.report_lib.GetSupportedTraceOffCpuModes(), [])
        with self.assertRaises(RuntimeError):
            self.report_lib.SetTraceOffCpuMode('on-cpu')

    def test_set_sample_filter(self):
        """ Test using ReportLib.SetSampleFilter(). """
        def get_threads_for_filter(filters: List[str]) -> Set[int]:
            self.report_lib.Close()
            self.report_lib = ReportLib()
            self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_display_bitmaps.data'))
            self.report_lib.SetSampleFilter(filters)
            threads = set()
            while self.report_lib.GetNextSample():
                sample = self.report_lib.GetCurrentSample()
                threads.add(sample.tid)
            return threads

        self.assertNotIn(31850, get_threads_for_filter(['--exclude-pid', '31850']))
        self.assertIn(31850, get_threads_for_filter(['--include-pid', '31850']))
        self.assertNotIn(31881, get_threads_for_filter(['--exclude-tid', '31881']))
        self.assertIn(31881, get_threads_for_filter(['--include-tid', '31881']))
        self.assertNotIn(31881, get_threads_for_filter(
            ['--exclude-process-name', 'com.example.android.displayingbitmaps']))
        self.assertIn(31881, get_threads_for_filter(
            ['--include-process-name', 'com.example.android.displayingbitmaps']))
        self.assertNotIn(31850, get_threads_for_filter(
            ['--exclude-thread-name', 'com.example.android.displayingbitmaps']))
        self.assertIn(31850, get_threads_for_filter(
            ['--include-thread-name', 'com.example.android.displayingbitmaps']))

        # Check that thread name can have space.
        self.assertNotIn(31856, get_threads_for_filter(
            ['--exclude-thread-name', 'Jit thread pool']))
        self.assertIn(31856, get_threads_for_filter(['--include-thread-name', 'Jit thread pool']))

        with tempfile.NamedTemporaryFile('w', delete=False) as filter_file:
            filter_file.write('GLOBAL_BEGIN 684943449406175\nGLOBAL_END 684943449406176')
            filter_file.flush()
            threads = get_threads_for_filter(['--filter-file', filter_file.name])
            self.assertIn(31881, threads)
            self.assertNotIn(31850, threads)
        os.unlink(filter_file.name)

    def test_set_sample_filter_for_cpu(self):
        """ Test --cpu in ReportLib.SetSampleFilter(). """
        def get_cpus_for_filter(filters: List[str]) -> Set[int]:
            self.report_lib.Close()
            self.report_lib = ReportLib()
            self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_display_bitmaps.data'))
            self.report_lib.SetSampleFilter(filters)
            cpus = set()
            while self.report_lib.GetNextSample():
                sample = self.report_lib.GetCurrentSample()
                cpus.add(sample.cpu)
            return cpus

        cpus = get_cpus_for_filter(['--cpu', '0,1-2'])
        self.assertIn(0, cpus)
        self.assertIn(1, cpus)
        self.assertIn(2, cpus)
        self.assertNotIn(3, cpus)

    def test_aggregate_threads(self):
        """ Test using ReportLib.AggregateThreads(). """
        def get_thread_names(aggregate_regex_list: Optional[List[str]]) -> Dict[str, int]:
            self.report_lib.Close()
            self.report_lib = ReportLib()
            self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_display_bitmaps.data'))
            if aggregate_regex_list:
                self.report_lib.AggregateThreads(aggregate_regex_list)
            thread_names = {}
            while self.report_lib.GetNextSample():
                sample = self.report_lib.GetCurrentSample()
                thread_names[sample.thread_comm] = thread_names.get(sample.thread_comm, 0) + 1
            return thread_names
        thread_names = get_thread_names(None)
        self.assertEqual(thread_names['AsyncTask #3'], 6)
        self.assertEqual(thread_names['AsyncTask #4'], 13)
        thread_names = get_thread_names(['AsyncTask.*'])
        self.assertEqual(thread_names['AsyncTask.*'], 19)
        self.assertNotIn('AsyncTask #3', thread_names)
        self.assertNotIn('AsyncTask #4', thread_names)

    def test_no_demangle(self):
        """ Test using ReportLib.DisableDemangle(). """
        record_file = TestHelper.testdata_path('perf_display_bitmaps.data')
        self.report_lib.SetRecordFile(record_file)

        def get_symbol_names() -> Set[str]:
            symbol_names = set()
            while self.report_lib.GetNextSample():
                symbol = self.report_lib.GetSymbolOfCurrentSample()
                symbol_names.add(symbol.symbol_name)
            return symbol_names
        symbol_names = get_symbol_names()
        self.assertIn('art::InternTable::Table::VisitRoots(art::RootVisitor*)', symbol_names)
        self.assertNotIn('_ZN3art11InternTable5Table10VisitRootsEPNS_11RootVisitorE', symbol_names)
        self.report_lib.Close()
        self.report_lib = ReportLib()
        self.report_lib.SetRecordFile(record_file)
        self.report_lib.DisableDemangle()
        symbol_names = get_symbol_names()
        self.assertNotIn('art::InternTable::Table::VisitRoots(art::RootVisitor*)', symbol_names)
        self.assertIn('_ZN3art11InternTable5Table10VisitRootsEPNS_11RootVisitorE', symbol_names)

    def test_use_vmlinux(self):
        """ Test if we can use vmlinux in symfs_dir. """
        record_file = TestHelper.testdata_path('perf_test_vmlinux.data')
        # Create a symfs_dir.
        symfs_dir = Path('symfs_dir')
        symfs_dir.mkdir(exist_ok=True)
        shutil.copy(TestHelper.testdata_path('vmlinux'), symfs_dir)
        kernel_build_id = ReadElf(TestHelper.ndk_path).get_build_id(symfs_dir / 'vmlinux')
        (symfs_dir / 'build_id_list').write_text('%s=vmlinux' % kernel_build_id)

        # Check if vmlinux in symfs_dir is used, when we set record file before setting symfs_dir.
        self.report_lib.SetRecordFile(record_file)
        self.report_lib.SetSymfs(str(symfs_dir))
        sample = self.report_lib.GetNextSample()
        self.assertIsNotNone(sample)
        symbol = self.report_lib.GetSymbolOfCurrentSample()
        self.assertEqual(symbol.dso_name, "[kernel.kallsyms]")
        # vaddr_in_file and symbol_addr are adjusted after using vmlinux.
        self.assertEqual(symbol.vaddr_in_file, 0xffffffc008fb3e28)
        self.assertEqual(symbol.symbol_name, "_raw_spin_unlock_irq")
        self.assertEqual(symbol.symbol_addr, 0xffffffc008fb3e0c)
        self.assertEqual(symbol.symbol_len, 0x4c)

    def test_get_process_name(self):
        self.report_lib.SetRecordFile(TestHelper.testdata_path('perf_display_bitmaps.data'))
        expected_process_name = 'com.example.android.displayingbitmaps'
        while self.report_lib.GetNextSample():
            process_name = self.report_lib.GetProcessNameOfCurrentSample()
            self.assertEqual(process_name, expected_process_name)

    def test_all_build_ids(self):
        """Test if it is possible to collect all binaries with build ids."""
        record_file = TestHelper.testdata_path("runtest_two_functions_arm64_perf.data")
        self.report_lib.SetRecordFile(record_file)
        self.assertEqual(
            self.report_lib.GetAllBuildIds(),
            {'/apex/com.android.runtime/lib64/bionic/libc.so':
             '0x43dd431c97ac668afc7e90ace442d58400000000',
             '/data/local/tmp/simpleperf_runtest_two_functions_arm64':
             '0xb4f1b49b0fe9e34e78fb14e5374c930c00000000'}
        )

    def test_symbols(self):
        record_file = TestHelper.testdata_path("runtest_two_functions_arm64_perf.data")
        self.report_lib.SetRecordFile(record_file)
        self.assertEqual(set(self.report_lib.GetSymbols("/data/local/tmp/simpleperf_runtest_two_functions_arm64")),
                         set([(4172, 112, 'Function1()'),
                              (4284, 112, 'Function2()'),
                              (4396, 28, 'main')]))
        self.assertEqual(self.report_lib.GetSymbols("/nonexistent_file.so"), None)

    def test_etm_timestamp_conversion(self):
        """This test checks if timestamp conversion is working between perf timestamps and ETM
        timestamps. For this, the following assembly program was used:

          .text
          .global _start

          _start:
                  // loop some
                  mov x0, #10000
          first_loop:
                  sub x0, x0, #1
                  cbnz x0, first_loop
                  // call getpid
                  mov x8, #172
                  svc #0
                  // loop some more
                  mov x0, #10000
          second_loop:
                  sub x0, x0, #1
                  cbnz x0, second_loop
                  // exit
                  mov x0, #0
                  mov x8, #93
                  svc #0

        which was compiled with
           aarch64-linux-android35-clang simple.s -nostdlib -static -o simple

        The program loops some to give time for a timestamp to arrive, calls getpid, loops some
        more to let more timestamps arrive, and exits.

        This was then recorded with events 'cs-etm:u' and 'raw_syscalls:sys_enter:k'. The idea is
        that by tracing only userspace, we can ensure timestamp conversion is correct by checking
        the last timestamp before getpid and the first after it, and make sure that the sys_enter
        sample's timestamp is between the two.
        """
        record_file = TestHelper.testdata_path("perf_with_etm_sample_timestamps.data")
        self.report_lib.SetRecordFile(record_file)

        first_sample_timestamp = None
        data = {
            "timestamp_before": None,
            "timestamp_after": None,
            "seen_call": False,
            "syscall_returned": False,
        }
        def callback(trace_id, elem):
            if elem.elem_type == etm.ElemType.TIMESTAMP:
                if not data["syscall_returned"]:
                    data["timestamp_before"] = elem.timestamp
                elif not data["timestamp_after"]:
                    data["timestamp_after"] = elem.timestamp
            elif elem.elem_type == etm.ElemType.EXCEPTION:
                # Exception number 2 is "call", for system calls.
                if elem.exception_number == 2:
                    data["seen_call"] = True
            elif elem.elem_type == etm.ElemType.TRACE_ON:
                # There might be timestamps after the exception element, that indicate when the
                # exception happened. We want the first timestamp after the syscall has returned.
                # This will be after the next TRACE_ON element, which indicates that tracing has
                # resumed. Since we only traced userspace, this will mean that the system call has
                # returned.
                if data["seen_call"]:
                    data["syscall_returned"] = True

        self.report_lib.SetETMCallback(callback)

        while self.report_lib.GetNextSample():
            if not first_sample_timestamp:
                first_sample_timestamp = self.report_lib.GetCurrentSample().time

        # Ensure everything has been filled out.
        self.assertTrue(first_sample_timestamp)
        self.assertIsNotNone(data["timestamp_before"])
        self.assertIsNotNone(data["timestamp_after"])
        self.assertTrue(data["seen_call"])
        self.assertTrue(data["syscall_returned"])

        # Check if converting the sample to ETM time is correct.
        sample_in_etm = self.report_lib.ConvertPerfTimeToHWTime(first_sample_timestamp)
        self.assertLess(data["timestamp_before"], sample_in_etm)
        self.assertLess(sample_in_etm, data["timestamp_after"])

        # Check the other way around.
        before_in_perf = self.report_lib.ConvertHWTimeToPerfTime(data["timestamp_before"])
        after_in_perf = self.report_lib.ConvertHWTimeToPerfTime(data["timestamp_after"])
        self.assertLess(before_in_perf, first_sample_timestamp)
        self.assertLess(first_sample_timestamp, after_in_perf)


class TestProtoFileReportLib(TestBase):
    def test_smoke(self):
        report_lib = ProtoFileReportLib()
        report_lib.SetRecordFile(TestHelper.testdata_path('display_bitmaps.proto_data'))
        sample_count = 0
        while True:
            sample = report_lib.GetNextSample()
            if sample is None:
                report_lib.Close()
                break
            sample_count += 1
            event = report_lib.GetEventOfCurrentSample()
            self.assertEqual(event.name, 'cpu-clock')
            report_lib.GetSymbolOfCurrentSample()
            report_lib.GetCallChainOfCurrentSample()
        self.assertEqual(sample_count, 525)

    def convert_perf_data_to_proto_file(self, perf_data_path: str) -> str:
        simpleperf_path = get_host_binary_path('simpleperf')
        proto_file_path = 'perf.trace'
        subprocess.check_call([simpleperf_path, 'report-sample', '--show-callchain', '--protobuf',
                               '--remove-gaps', '0', '-i', perf_data_path, '-o', proto_file_path])
        return proto_file_path

    def test_set_trace_offcpu_mode(self):
        report_lib = ProtoFileReportLib()
        # GetSupportedTraceOffCpuModes() before SetRecordFile() triggers RuntimeError.
        with self.assertRaises(RuntimeError):
            report_lib.GetSupportedTraceOffCpuModes()

        mode_dict = {
            'on-cpu': {
                'cpu-clock:u': (208, 52000000),
                'sched:sched_switch': (0, 0),
            },
            'off-cpu': {
                'cpu-clock:u': (0, 0),
                'sched:sched_switch': (91, 344124304),
            },
            'on-off-cpu': {
                'cpu-clock:u': (208, 52000000),
                'sched:sched_switch': (91, 344124304),
            },
            'mixed-on-off-cpu': {
                'cpu-clock:u': (299, 396124304),
                'sched:sched_switch': (0, 0),
            },
        }

        proto_file_path = self.convert_perf_data_to_proto_file(
            TestHelper.testdata_path('perf_with_trace_offcpu_v2.data'))
        report_lib.SetRecordFile(proto_file_path)
        self.assertEqual(set(report_lib.GetSupportedTraceOffCpuModes()), set(mode_dict.keys()))
        for mode, expected_values in mode_dict.items():
            report_lib.Close()
            report_lib = ProtoFileReportLib()
            report_lib.SetRecordFile(proto_file_path)
            report_lib.SetTraceOffCpuMode(mode)

            cpu_clock_period = 0
            cpu_clock_samples = 0
            sched_switch_period = 0
            sched_switch_samples = 0
            while report_lib.GetNextSample():
                sample = report_lib.GetCurrentSample()
                event = report_lib.GetEventOfCurrentSample()
                if event.name == 'cpu-clock:u':
                    cpu_clock_period += sample.period
                    cpu_clock_samples += 1
                else:
                    self.assertEqual(event.name, 'sched:sched_switch')
                    sched_switch_period += sample.period
                    sched_switch_samples += 1
            self.assertEqual(cpu_clock_samples, expected_values['cpu-clock:u'][0])
            self.assertEqual(cpu_clock_period, expected_values['cpu-clock:u'][1])
            self.assertEqual(sched_switch_samples, expected_values['sched:sched_switch'][0])
            self.assertEqual(sched_switch_period, expected_values['sched:sched_switch'][1])

        # Check trace-offcpu modes on a profile not recorded with --trace-offcpu.
        report_lib.Close()
        report_lib = ProtoFileReportLib()
        proto_file_path = self.convert_perf_data_to_proto_file(
            TestHelper.testdata_path('perf.data'))
        report_lib.SetRecordFile(proto_file_path)
        self.assertEqual(report_lib.GetSupportedTraceOffCpuModes(), [])

    def test_add_proguard_mapping_file(self):
        report_lib = ProtoFileReportLib()
        with self.assertRaises(ValueError):
            report_lib.AddProguardMappingFile('non_exist_file')
        proguard_mapping_file = TestHelper.testdata_path('proguard_mapping.txt')
        report_lib.AddProguardMappingFile(proguard_mapping_file)
        report_lib.Close()

    def test_de_obfuscate(self):
        report_lib = ProtoFileReportLib()
        proto_file_path = self.convert_perf_data_to_proto_file(
            TestHelper.testdata_path('perf_need_proguard_mapping.data'))
        report_lib.SetRecordFile(proto_file_path)
        report_lib.AddProguardMappingFile(TestHelper.testdata_path('proguard_mapping.txt'))
        symbol_names = set()
        while report_lib.GetNextSample():
            symbol = report_lib.GetSymbolOfCurrentSample()
            symbol_names.add(symbol.symbol_name)
        self.assertIn('androidx.fragment.app.FragmentActivity.startActivityForResult', symbol_names)
        report_lib.Close()

    def test_trace_data_consistency(self) -> None:
        test_file: str = TestHelper.testdata_path('perf_display_bitmaps.data')

        proto_report_lib = ProtoFileReportLib()
        report_lib = ReportLib()

        self.assertIsNotNone(proto_report_lib)
        self.assertIsNotNone(report_lib)

        proto_report_lib.SetRecordFile(self.convert_perf_data_to_proto_file(test_file))
        report_lib.SetRecordFile(test_file)

        proto_sample: ProtoSample | None = None
        while proto_sample := proto_report_lib.GetNextSample():
            sample: SampleStruct | None = report_lib.GetNextSample()
            self.assertIsNotNone(sample)

            sample_symbol: SymbolStruct = report_lib.GetSymbolOfCurrentSample()
            self.assertEqual(proto_sample.ip, sample_symbol.vaddr_in_file)

            proto_callchain: ProtoCallChain = proto_report_lib.GetCallChainOfCurrentSample()
            callchain: CallChainStructure = report_lib.GetCallChainOfCurrentSample()
            self.assertEqual(proto_callchain.nr, callchain.nr)

            for i in range(proto_callchain.nr):
                self.assertEqual(proto_callchain.entries[i].ip,
                                 callchain.entries[i].symbol.vaddr_in_file)
                self.assertEqual(proto_callchain.entries[i].symbol.vaddr_in_file,
                                 callchain.entries[i].symbol.vaddr_in_file)
                self.assertEqual(proto_callchain.entries[i].symbol.symbol_name,
                                 callchain.entries[i].symbol.symbol_name)

        report_lib.Close()
        proto_report_lib.Close()


if __name__ == "__main__":
    run_unit_tests("report_lib_test")
