#!/usr/bin/env python3
#
# Copyright (C) 2016 The Android Open Source Project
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
#

"""simpleperf_report_lib.py: a python wrapper of libsimpleperf_report.so.
   Used to access samples in perf.data.

"""

import collections
from collections import namedtuple
import ctypes as ct
import etm_types as etm
from pathlib import Path
import struct
from typing import Any, Callable, Dict, List, Optional, Tuple, Union

from simpleperf_utils import (bytes_to_str, get_host_binary_path, is_windows, log_exit,
                              str_to_bytes, Log, ReportLibOptions)


def _is_null(p: Optional[ct._Pointer]) -> bool:
    if p:
        return False
    return ct.cast(p, ct.c_void_p).value is None


def _char_pt(s: str) -> bytes:
    return str_to_bytes(s)


def _char_pt_to_str(char_pt: ct.c_char_p) -> str:
    return bytes_to_str(char_pt)


def _check(cond: bool, failmsg: str):
    if not cond:
        raise RuntimeError(failmsg)


def _load_native_libsimpleperf_report(native_lib_path: Optional[str] = None) -> ct.CDLL:
    """Loads the native libsimpleperf_report library and its dependencies.

    This function finds and loads the required native library for reporting. On
    Windows, it also handles loading of dependent libraries like libwinpthread.

    Args:
        native_lib_path: An optional path to the native library. If not
            provided, the function will search for it in standard locations.

    Returns:
        A ctypes.CDLL object for the loaded native library.

    Raises:
        FileNotFoundError: If the main native library or its dependencies
            cannot be found.
    """
    # As the windows dll is built with mingw we need to load 'libwinpthread-1.dll'.
    if is_windows():
        windows_pthread_path = get_host_binary_path('libwinpthread-1.dll')
        if windows_pthread_path is None:
            raise FileNotFoundError('Could not find dependent library: libwinpthread-1.dll')
        ct.CDLL(windows_pthread_path)

    if native_lib_path is None:
        native_lib_path = get_host_binary_path('libsimpleperf_report.so')
        if native_lib_path is None:
            raise FileNotFoundError('Could not find native library: libsimpleperf_report.so')

    return ct.CDLL(native_lib_path)


class SampleStruct(ct.Structure):
    """ Instance of a sample in perf.data.
        ip: the program counter of the thread generating the sample.
        pid: process id (or thread group id) of the thread generating the sample.
        tid: thread id.
        thread_comm: thread name.
        time: time at which the sample was generated. The value is in nanoseconds.
              The clock is decided by the --clockid option in `simpleperf record`.
        in_kernel: whether the instruction is in kernel space or user space.
        cpu: the cpu generating the sample.
        period: count of events have happened since last sample. For example, if we use
             -e cpu-cycles, it means how many cpu-cycles have happened.
             If we use -e cpu-clock, it means how many nanoseconds have passed.
    """
    _fields_ = [('ip', ct.c_uint64),
                ('pid', ct.c_uint32),
                ('tid', ct.c_uint32),
                ('_thread_comm', ct.c_char_p),
                ('time', ct.c_uint64),
                ('_in_kernel', ct.c_uint32),
                ('cpu', ct.c_uint32),
                ('period', ct.c_uint64)]

    @property
    def thread_comm(self) -> str:
        return _char_pt_to_str(self._thread_comm)

    @property
    def in_kernel(self) -> bool:
        return bool(self._in_kernel)


class TracingFieldFormatStruct(ct.Structure):
    """Format of a tracing field.
       name: name of the field.
       offset: offset of the field in tracing data.
       elem_size: size of the element type.
       elem_count: the number of elements in this field, more than one if the field is an array.
       is_signed: whether the element type is signed or unsigned.
       is_dynamic: whether the element is a dynamic string.
    """
    _fields_ = [('_name', ct.c_char_p),
                ('offset', ct.c_uint32),
                ('elem_size', ct.c_uint32),
                ('elem_count', ct.c_uint32),
                ('is_signed', ct.c_uint32),
                ('is_dynamic', ct.c_uint32)]

    _unpack_key_dict = {1: 'b', 2: 'h', 4: 'i', 8: 'q'}

    @property
    def name(self) -> str:
        return _char_pt_to_str(self._name)

    def parse_value(self, data: ct.c_char_p) -> Union[str, bytes, List[bytes]]:
        """ Parse value of a field in a tracepoint event.
            The return value depends on the type of the field, and can be an int value, a string,
            an array of int values, etc. If the type can't be parsed, return a byte array or an
            array of byte arrays.
        """
        if self.is_dynamic:
            offset, max_len = struct.unpack('<HH', data[self.offset:self.offset + 4])
            try:
                length = 0
                while length < max_len and bytes_to_str(data[offset + length]) != '\x00':
                    length += 1
                return bytes_to_str(data[offset: offset + length])
            except UnicodeDecodeError:
                return data[offset: offset + max_len]

        if self.elem_count > 1 and self.elem_size == 1:
            # Probably the field is a string.
            # Don't use self.is_signed, which has different values on x86 and arm.
            try:
                length = 0
                while length < self.elem_count and bytes_to_str(
                        data[self.offset + length]) != '\x00':
                    length += 1
                return bytes_to_str(data[self.offset: self.offset + length])
            except UnicodeDecodeError:
                pass
        unpack_key = self._unpack_key_dict.get(self.elem_size)
        if unpack_key:
            if not self.is_signed:
                unpack_key = unpack_key.upper()
            value = struct.unpack('%d%s' % (self.elem_count, unpack_key),
                                  data[self.offset:self.offset + self.elem_count * self.elem_size])
        else:
            # Since we don't know the element type, just return the bytes.
            value = []
            offset = self.offset
            for _ in range(self.elem_count):
                value.append(data[offset: offset + self.elem_size])
                offset += self.elem_size
        if self.elem_count == 1:
            value = value[0]
        return value


class TracingDataFormatStruct(ct.Structure):
    """Format of tracing data of a tracepoint event, like
       https://www.kernel.org/doc/html/latest/trace/events.html#event-formats.
       size: total size of all fields in the tracing data.
       field_count: the number of fields.
       fields: an array of fields.
    """
    _fields_ = [('size', ct.c_uint32),
                ('field_count', ct.c_uint32),
                ('fields', ct.POINTER(TracingFieldFormatStruct))]


class EventStruct(ct.Structure):
    """Event type of a sample.
       name: name of the event type.
       tracing_data_format: only available when it is a tracepoint event.
    """
    _fields_ = [('_name', ct.c_char_p),
                ('tracing_data_format', TracingDataFormatStruct)]

    @property
    def name(self) -> str:
        return _char_pt_to_str(self._name)


class MappingStruct(ct.Structure):
    """ A mapping area in the monitored threads, like the content in /proc/<pid>/maps.
        start: start addr in memory.
        end: end addr in memory.
        pgoff: offset in the mapped shared library.
    """
    _fields_ = [('start', ct.c_uint64),
                ('end', ct.c_uint64),
                ('pgoff', ct.c_uint64)]


class SymbolStruct(ct.Structure):
    """ Symbol info of the instruction hit by a sample or a callchain entry of a sample.
        dso_name: path of the shared library containing the instruction.
        vaddr_in_file: virtual address of the instruction in the shared library.
        symbol_name: name of the function containing the instruction.
        symbol_addr: start addr of the function containing the instruction.
        symbol_len: length of the function in the shared library.
        mapping: the mapping area hit by the instruction.
    """
    _fields_ = [('_dso_name', ct.c_char_p),
                ('vaddr_in_file', ct.c_uint64),
                ('_symbol_name', ct.c_char_p),
                ('symbol_addr', ct.c_uint64),
                ('symbol_len', ct.c_uint64),
                ('mapping', ct.POINTER(MappingStruct))]

    @property
    def dso_name(self) -> str:
        return _char_pt_to_str(self._dso_name)

    @property
    def symbol_name(self) -> str:
        return _char_pt_to_str(self._symbol_name)


class CallChainEntryStructure(ct.Structure):
    """ A callchain entry of a sample.
        ip: the address of the instruction of the callchain entry.
        symbol: symbol info of the callchain entry.
    """
    _fields_ = [('ip', ct.c_uint64),
                ('symbol', SymbolStruct)]


class CallChainStructure(ct.Structure):
    """ Callchain info of a sample.
        nr: number of entries in the callchain.
        entries: a pointer to an array of CallChainEntryStructure.

        For example, if a sample is generated when a thread is running function C
        with callchain function A -> function B -> function C.
        Then nr = 2, and entries = [function B, function A].
    """
    _fields_ = [('nr', ct.c_uint32),
                ('entries', ct.POINTER(CallChainEntryStructure))]


class EventCounterStructure(ct.Structure):
    """ An event counter.
        name: the name of the event.
        id: the id of the counter.
        count: the count value for corresponding counter id.
    """
    _fields_ = [('_name', ct.c_char_p),
                ('id', ct.c_uint64),
                ('count', ct.c_uint64)]

    @property
    def name(self) -> str:
        return _char_pt_to_str(self._name)


class EventCountersViewStructure(ct.Structure):
    """ An array of event counter.
        nr: number of event counters in the array.
        event_counter: a pointer to an array of EventCounterStructure.
    """
    _fields_ = [('nr', ct.c_size_t),
                ('event_counter', ct.POINTER(EventCounterStructure))]


class FeatureSectionStructure(ct.Structure):
    """ A feature section in perf.data to store information like record cmd, device arch, etc.
        data: a pointer to a buffer storing the section data.
        data_size: data size in bytes.
    """
    _fields_ = [('data', ct.POINTER(ct.c_char)),
                ('data_size', ct.c_uint32)]


class BuildIdPairStructure(ct.Structure):
    _fields_ = [("build_id", ct.POINTER(ct.c_char)),
                ("filename", ct.c_char_p)]


class DsoAddress(ct.Structure):
    _fields_ = [('path', ct.c_char_p),
                ('offset', ct.c_uint64)]


class Thread(ct.Structure):
    _fields_ = [('pid', ct.c_int),
                ('tid', ct.c_int),
                ('comm', ct.c_char_p)]


class ReportLibStructure(ct.Structure):
    _fields_ = []


def SetReportOptionsForReportLib(report_lib, options: ReportLibOptions):
    if options.proguard_mapping_files:
        for file_path in options.proguard_mapping_files:
            report_lib.AddProguardMappingFile(file_path)
    if options.show_art_frames:
        report_lib.ShowArtFrames(True)
    if options.remove_method:
        for name in options.remove_method:
            report_lib.RemoveMethod(name)
    if options.trace_offcpu:
        report_lib.SetTraceOffCpuMode(options.trace_offcpu)
    if options.sample_filters:
        report_lib.SetSampleFilter(options.sample_filters)
    if options.aggregate_threads:
        report_lib.AggregateThreads(options.aggregate_threads)
    if options.no_demangle:
        report_lib.DisableDemangle()


# pylint: disable=invalid-name
class ReportLib(object):
    """ Read contents from perf.data. """

    def __init__(self, native_lib_path: Optional[str] = None):
        self._lib = _load_native_libsimpleperf_report(native_lib_path)
        self._CreateReportLibFunc = self._lib.CreateReportLib
        self._CreateReportLibFunc.restype = ct.POINTER(ReportLibStructure)
        self._DestroyReportLibFunc = self._lib.DestroyReportLib
        self._SetLogSeverityFunc = self._lib.SetLogSeverity
        self._SetSymfsFunc = self._lib.SetSymfs
        self._SetRecordFileFunc = self._lib.SetRecordFile
        self._SetKallsymsFileFunc = self._lib.SetKallsymsFile
        self._ShowIpForUnknownSymbolFunc = self._lib.ShowIpForUnknownSymbol
        self._ShowArtFramesFunc = self._lib.ShowArtFrames
        self._RemoveMethodFunc = self._lib.RemoveMethod
        self._RemoveMethodFunc.restype = ct.c_bool
        self._MergeJavaMethodsFunc = self._lib.MergeJavaMethods
        self._AddProguardMappingFileFunc = self._lib.AddProguardMappingFile
        self._AddProguardMappingFileFunc.restype = ct.c_bool
        self._GetSupportedTraceOffCpuModesFunc = self._lib.GetSupportedTraceOffCpuModes
        self._GetSupportedTraceOffCpuModesFunc.restype = ct.c_char_p
        self._SetTraceOffCpuModeFunc = self._lib.SetTraceOffCpuMode
        self._SetTraceOffCpuModeFunc.restype = ct.c_bool
        self._SetSampleFilterFunc = self._lib.SetSampleFilter
        self._SetSampleFilterFunc.restype = ct.c_bool
        self._AggregateThreadsFunc = self._lib.AggregateThreads
        self._AggregateThreadsFunc.restype = ct.c_bool
        self._DisableDemangleFunc = self._lib.DisableDemangle
        self._GetNextSampleFunc = self._lib.GetNextSample
        self._GetNextSampleFunc.restype = ct.POINTER(SampleStruct)
        self._GetEventOfCurrentSampleFunc = self._lib.GetEventOfCurrentSample
        self._GetEventOfCurrentSampleFunc.restype = ct.POINTER(EventStruct)
        self._GetSymbolOfCurrentSampleFunc = self._lib.GetSymbolOfCurrentSample
        self._GetSymbolOfCurrentSampleFunc.restype = ct.POINTER(SymbolStruct)
        self._GetCallChainOfCurrentSampleFunc = self._lib.GetCallChainOfCurrentSample
        self._GetCallChainOfCurrentSampleFunc.restype = ct.POINTER(CallChainStructure)
        self._GetEventCountersOfCurrentSampleFunc = self._lib.GetEventCountersOfCurrentSample
        self._GetEventCountersOfCurrentSampleFunc.restype = ct.POINTER(EventCountersViewStructure)
        self._GetTracingDataOfCurrentSampleFunc = self._lib.GetTracingDataOfCurrentSample
        self._GetTracingDataOfCurrentSampleFunc.restype = ct.POINTER(ct.c_char)
        self._GetProcessNameOfCurrentSampleFunc = self._lib.GetProcessNameOfCurrentSample
        self._GetProcessNameOfCurrentSampleFunc.restype = ct.c_char_p
        self._GetBuildIdForPathFunc = self._lib.GetBuildIdForPath
        self._GetBuildIdForPathFunc.restype = ct.c_char_p
        self._GetFeatureSection = self._lib.GetFeatureSection
        self._GetFeatureSection.restype = ct.POINTER(FeatureSectionStructure)
        self._GetAllBuildIds = self._lib.GetAllBuildIds
        self._GetAllBuildIds.restype = ct.POINTER(BuildIdPairStructure)
        self._ETMCallbackType = ct.CFUNCTYPE(
            None, ct.c_uint8, ct.POINTER(etm.GenericTraceElement))
        self._SetETMCallback = self._lib.SetETMCallback
        self._SetETMCallback.argtypes = [ct.POINTER(ReportLibStructure), self._ETMCallbackType]
        self._ConvertETMAddressToVaddrInFile = self._lib.ConvertETMAddressToVaddrInFile
        self._ConvertETMAddressToVaddrInFile.restype = DsoAddress
        self._ConvertETMAddressToVaddrInFile.argtypes = [
            ct.POINTER(ReportLibStructure), ct.c_uint8, ct.c_uint64]
        self._GetThread = self._lib.GetThread
        self._GetThread.restype = Thread
        self._GetThread.argtypes = [ct.POINTER(ReportLibStructure), ct.c_int]
        self._ReadSymbolsForPath = self._lib.ReadSymbolsForPath
        self._ReadSymbolsForPath.restype = ct.POINTER(SymbolStruct)
        self._ConvertPerfTimeToHWTime = self._lib.ConvertPerfTimeToHWTime
        self._ConvertPerfTimeToHWTime.restype = ct.c_uint64
        self._ConvertPerfTimeToHWTime.argtypes = [ct.POINTER(ReportLibStructure), ct.c_uint64]
        self._ConvertHWTimeToPerfTime = self._lib.ConvertHWTimeToPerfTime
        self._ConvertHWTimeToPerfTime.restype = ct.c_uint64
        self._ConvertHWTimeToPerfTime.argtypes = [ct.POINTER(ReportLibStructure), ct.c_uint64]
        self._instance = self._CreateReportLibFunc()
        assert not _is_null(self._instance)

        self.meta_info: Optional[Dict[str, str]] = None
        self.current_sample: Optional[SampleStruct] = None
        self.record_cmd: Optional[str] = None
        self.callback: Optional[ct._FuncPointer] = None

        if Log.initialized:
            level: int = Log.logger.getEffectiveLevel()
            self.SetLogSeverity(Log.get_level_name(level))

    def Close(self):
        if self._instance:
            self._DestroyReportLibFunc(self._instance)
            self._instance = None

    def SetReportOptions(self, options: ReportLibOptions):
        """ Set report options in one call. """
        SetReportOptionsForReportLib(self, options)

    def SetLogSeverity(self, log_level: str):
        """ Set log severity of native lib, can be verbose,debug,info,error,fatal."""
        cond: bool = self._SetLogSeverityFunc(self.getInstance(), _char_pt(log_level))
        _check(cond, 'Failed to set log level')

    def SetSymfs(self, symfs_dir: str):
        """ Set directory used to find symbols."""
        cond: bool = self._SetSymfsFunc(self.getInstance(), _char_pt(symfs_dir))
        _check(cond, 'Failed to set symbols directory')

    def SetRecordFile(self, record_file: str):
        """ Set the path of record file, like perf.data."""
        cond: bool = self._SetRecordFileFunc(self.getInstance(), _char_pt(record_file))
        _check(cond, 'Failed to set record file')

    def ShowIpForUnknownSymbol(self):
        self._ShowIpForUnknownSymbolFunc(self.getInstance())

    def ShowArtFrames(self, show: bool = True):
        """ Show frames of internal methods of the Java interpreter. """
        self._ShowArtFramesFunc(self.getInstance(), show)

    def RemoveMethod(self, method_name_regex: str):
        """ Remove methods with name containing method_name_regex. """
        res = self._RemoveMethodFunc(self.getInstance(), _char_pt(method_name_regex))
        _check(res, f'failed to call RemoveMethod({method_name_regex})')

    def MergeJavaMethods(self, merge: bool = True):
        """ This option merges jitted java methods with the same name but in different jit
            symfiles. If possible, it also merges jitted methods with interpreted methods,
            by mapping jitted methods to their corresponding dex files.
            Side effects:
              It only works at method level, not instruction level.
              It makes symbol.vaddr_in_file and symbol.mapping not accurate for jitted methods.
            Java methods are merged by default.
        """
        self._MergeJavaMethodsFunc(self.getInstance(), merge)

    def AddProguardMappingFile(self, mapping_file: Union[str, Path]):
        """ Add proguard mapping.txt to de-obfuscate method names. """
        if not self._AddProguardMappingFileFunc(self.getInstance(), _char_pt(str(mapping_file))):
            raise ValueError(f'failed to add proguard mapping file: {mapping_file}')

    def SetKallsymsFile(self, kallsym_file: str):
        """ Set the file path to a copy of the /proc/kallsyms file (for off device decoding) """
        cond: bool = self._SetKallsymsFileFunc(self.getInstance(), _char_pt(kallsym_file))
        _check(cond, 'Failed to set kallsyms file')

    def GetSupportedTraceOffCpuModes(self) -> List[str]:
        """ Get trace-offcpu modes supported by the recording file. It should be called after
            SetRecordFile(). The modes are only available for profiles recorded with --trace-offcpu
            option. All possible modes are:
              on-cpu:           report on-cpu samples with period representing time spent on cpu
              off-cpu:          report off-cpu samples with period representing time spent off cpu
              on-off-cpu:       report both on-cpu samples and off-cpu samples, which can be split
                                by event name.
              mixed-on-off-cpu: report on-cpu and off-cpu samples under the same event name.
        """
        modes_str = self._GetSupportedTraceOffCpuModesFunc(self.getInstance())
        _check(not _is_null(modes_str), 'Failed to call GetSupportedTraceOffCpuModes()')
        modes_str = _char_pt_to_str(modes_str)
        return modes_str.split(',') if modes_str else []

    def SetTraceOffCpuMode(self, mode: str):
        """ Set trace-offcpu mode. It should be called after SetRecordFile(). The mode should be
            one of the modes returned by GetSupportedTraceOffCpuModes().
        """
        res: bool = self._SetTraceOffCpuModeFunc(self.getInstance(), _char_pt(mode))
        _check(res, f'Failed to call SetTraceOffCpuMode({mode})')

    def SetSampleFilter(self, filters: List[str]):
        """ Set options used to filter samples. Available options are:
            --exclude-pid pid1,pid2,...   Exclude samples for selected processes.
            --exclude-tid tid1,tid2,...   Exclude samples for selected threads.
            --exclude-process-name process_name_regex   Exclude samples for processes with name
                                                        containing the regular expression.
            --exclude-thread-name thread_name_regex     Exclude samples for threads with name
                                                        containing the regular expression.
            --include-pid pid1,pid2,...   Include samples for selected processes.
            --include-tid tid1,tid2,...   Include samples for selected threads.
            --include-process-name process_name_regex   Include samples for processes with name
                                                        containing the regular expression.
            --include-thread-name thread_name_regex     Include samples for threads with name
                                                        containing the regular expression.
            --filter-file <file>          Use filter file to filter samples based on timestamps. The
                                          file format is in doc/sampler_filter.md.

            The filter argument should be a concatenation of options.
        """
        filter_array = (ct.c_char_p * len(filters))()
        filter_array[:] = [_char_pt(f) for f in filters]
        res: bool = self._SetSampleFilterFunc(self.getInstance(), filter_array, len(filters))
        _check(res, f'Failed to call SetSampleFilter({filters})')

    def AggregateThreads(self, thread_name_regex_list: List[str]):
        """ Given a list of thread name regex, threads with names matching the same regex are merged
            into one thread. As a result, samples from different threads (like a thread pool) can be
            shown in one flamegraph.
        """
        regex_array = (ct.c_char_p * len(thread_name_regex_list))()
        regex_array[:] = [_char_pt(f) for f in thread_name_regex_list]
        res: bool = self._AggregateThreadsFunc(
            self.getInstance(),
            regex_array, len(thread_name_regex_list))
        _check(res, f'Failed to call AggregateThreads({thread_name_regex_list})')

    def DisableDemangle(self):
        """ Don't demangle symbol names. """
        self._DisableDemangleFunc(self.getInstance())

    def GetNextSample(self) -> Optional[SampleStruct]:
        """ Return the next sample. If no more samples, return None. """
        psample = self._GetNextSampleFunc(self.getInstance())
        if _is_null(psample):
            self.current_sample = None
        else:
            self.current_sample = psample[0]
        return self.current_sample

    def GetCurrentSample(self) -> Optional[SampleStruct]:
        return self.current_sample

    def GetEventOfCurrentSample(self) -> EventStruct:
        event = self._GetEventOfCurrentSampleFunc(self.getInstance())
        assert not _is_null(event)
        return event[0]

    def GetSymbolOfCurrentSample(self) -> SymbolStruct:
        symbol = self._GetSymbolOfCurrentSampleFunc(self.getInstance())
        assert not _is_null(symbol)
        return symbol[0]

    def GetCallChainOfCurrentSample(self) -> CallChainStructure:
        callchain = self._GetCallChainOfCurrentSampleFunc(self.getInstance())
        assert not _is_null(callchain)
        return callchain[0]

    def GetEventCountersOfCurrentSample(self) -> EventCountersViewStructure:
        event_counters = self._GetEventCountersOfCurrentSampleFunc(self.getInstance())
        assert not _is_null(event_counters)
        return event_counters[0]

    def GetTracingDataOfCurrentSample(self) -> Optional[Dict[str, Any]]:
        data = self._GetTracingDataOfCurrentSampleFunc(self.getInstance())
        if _is_null(data):
            return None
        event = self.GetEventOfCurrentSample()
        result = collections.OrderedDict()
        for i in range(event.tracing_data_format.field_count):
            field = event.tracing_data_format.fields[i]
            result[field.name] = field.parse_value(data)
        return result

    def GetProcessNameOfCurrentSample(self) -> str:
        return _char_pt_to_str(self._GetProcessNameOfCurrentSampleFunc(self.getInstance()))

    def GetBuildIdForPath(self, path: str) -> str:
        build_id = self._GetBuildIdForPathFunc(self.getInstance(), _char_pt(path))
        assert not _is_null(build_id)
        return _char_pt_to_str(build_id)

    def GetRecordCmd(self) -> str:
        if self.record_cmd is not None:
            return self.record_cmd
        self.record_cmd = ''
        feature_data = self._GetFeatureSection(self.getInstance(), _char_pt('cmdline'))
        if not _is_null(feature_data):
            void_p = ct.cast(feature_data[0].data, ct.c_void_p)
            arg_count = ct.cast(void_p, ct.POINTER(ct.c_uint32)).contents.value
            void_p.value += 4
            args = []
            for _ in range(arg_count):
                str_len = ct.cast(void_p, ct.POINTER(ct.c_uint32)).contents.value
                void_p.value += 4
                char_p = ct.cast(void_p, ct.POINTER(ct.c_char))
                current_str = ''
                for j in range(str_len):
                    c = bytes_to_str(char_p[j])
                    if c != '\0':
                        current_str += c
                if ' ' in current_str:
                    current_str = '"' + current_str + '"'
                args.append(current_str)
                void_p.value += str_len
            self.record_cmd = ' '.join(args)
        return self.record_cmd

    def _GetFeatureString(self, feature_name: str) -> str:
        feature_data = self._GetFeatureSection(self.getInstance(), _char_pt(feature_name))
        result = ''
        if not _is_null(feature_data):
            void_p = ct.cast(feature_data[0].data, ct.c_void_p)
            str_len = ct.cast(void_p, ct.POINTER(ct.c_uint32)).contents.value
            void_p.value += 4
            char_p = ct.cast(void_p, ct.POINTER(ct.c_char))
            for i in range(str_len):
                c = bytes_to_str(char_p[i])
                if c == '\0':
                    break
                result += c
        return result

    def GetArch(self) -> str:
        return self._GetFeatureString('arch')

    def MetaInfo(self) -> Dict[str, str]:
        """ Return a string to string map stored in meta_info section in perf.data.
            It is used to pass some short meta information.
        """
        if self.meta_info is None:
            self.meta_info = {}
            feature_data = self._GetFeatureSection(self.getInstance(), _char_pt('meta_info'))
            if not _is_null(feature_data):
                str_list = []
                data = feature_data[0].data
                data_size = feature_data[0].data_size
                current_str = ''
                for i in range(data_size):
                    c = bytes_to_str(data[i])
                    if c != '\0':
                        current_str += c
                    else:
                        str_list.append(current_str)
                        current_str = ''
                for i in range(0, len(str_list), 2):
                    self.meta_info[str_list[i]] = str_list[i + 1]
        return self.meta_info

    def getInstance(self) -> ct._Pointer:
        if self._instance is None:
            raise Exception('Instance is Closed')
        return self._instance

    def GetAllBuildIds(self) -> Dict[str, str]:
        """Return a dictionary mapping all filenames to their build ids.
        """
        ids = self._GetAllBuildIds(self.getInstance())
        if not ids:
            return {}

        result = {}
        i = 0
        while ids[i].filename:
            filename = _char_pt_to_str(ids[i].filename)
            # A build_id is always 20 bytes long.
            build_id = f"0x{ids[i].build_id[0:20].hex()}"
            result[filename] = build_id
            i += 1

        return result

    def SetETMCallback(self, callback: Callable[[int, etm.GenericTraceElement], None]) -> None:
        """Set the callback to be called while decoding ETM traces. The callback will be called
           for every element. The callback will receive the following parameters:
           trace_id: CoreSight Trace ID that identifies the trace source.
           elem: the decoded element as etm_types.GenericTraceElement.
        """
        def inner(trace_id, elem):
            callback(trace_id, elem.contents)

        # Save the callback, preventing GC from taking it.
        self.callback = self._ETMCallbackType(inner)
        self._SetETMCallback(self.getInstance(), self.callback)

    def ConvertETMAddressToVaddrInFile(self, trace_id: int, addr: int) -> Optional[Tuple[str, int]]:
        """Given the trace id and a virtual address in an ETM trace, return a tuple containing the
           path to the DSO and the offset inside it. If the address is not mapped, return
           None.
        """
        v = self._ConvertETMAddressToVaddrInFile(self.getInstance(), trace_id, addr)
        if v.path:
            path = _char_pt_to_str(v.path)
            return (path, v.offset)
        return None

    def GetThread(self, tid: int) -> Optional[Tuple[int, int, str]]:
        """Return a tuple containing PID, TID and comm for the given TID. If the thread is not found, return
           None.
        """
        r = self._GetThread(self.getInstance(), tid)
        if r.pid != -1:
            return (r.pid, r.tid, _char_pt_to_str(r.comm))
        else:
            return None

    def GetSymbols(self, path: str) -> Optional[List[Tuple[int, int, str]]]:
        """Return a list of symbols for path, in the form of tuples of start address,
           length and name.
        """
        symbols = self._ReadSymbolsForPath(self.getInstance(), _char_pt(path))
        if not symbols:
            return None

        i = 0
        result = []
        while symbols[i]._symbol_name:
            result.append((symbols[i].symbol_addr,
                           symbols[i].symbol_len,
                           symbols[i].symbol_name))
            i += 1

        return result

    def ConvertPerfTimeToHWTime(self, timestamp: int) -> int:
        """Convert perf timestamp to hardware timestamp (e.g. ETM timestamp)."""
        return self._ConvertPerfTimeToHWTime(self.getInstance(), timestamp)

    def ConvertHWTimeToPerfTime(self, timestamp: int) -> int:
        """Convert hardware timestamp (e.g. ETM timestamp) to perf timestamp."""
        return self._ConvertHWTimeToPerfTime(self.getInstance(), timestamp)


ProtoSample = namedtuple('ProtoSample', ['ip', 'pid', 'tid',
                         'thread_comm', 'time', 'in_kernel', 'cpu', 'period'])
ProtoEvent = namedtuple('ProtoEvent', ['name', 'tracing_data_format'])
ProtoSymbol = namedtuple(
    'ProtoSymbol',
    ['dso_name', 'vaddr_in_file', 'symbol_name', 'symbol_addr', 'symbol_len', 'mapping'])
ProtoMapping = namedtuple('ProtoMapping', ['start', 'end', 'pgoff'])
ProtoCallChain = namedtuple('ProtoCallChain', ['nr', 'entries'])
ProtoCallChainEntry = namedtuple('ProtoCallChainEntry', ['ip', 'symbol'])


class ReportUtilsStructure(ct.Structure):
    _fields_ = []


class ProtoFileReportLib:
    """ Read contents from profile in cmd_report_sample.proto format.
        It is generated by `simpleperf report-sample`.
    """

    _report_sample_pb2 = None

    @staticmethod
    def is_supported_format(record_file: Path) -> bool:
        """ Check if the record file is in cmd_report_sample.proto format.
            Return True if it is, False otherwise.
        """
        with open(record_file, 'rb') as fh:
            data = fh.read(10)
            if data == b'SIMPLEPERF':
                return True
        return False

    @staticmethod
    def get_report_sample_pb2():
        if ProtoFileReportLib._report_sample_pb2 is None:
            try:
                import report_sample_pb2
                ProtoFileReportLib._report_sample_pb2 = report_sample_pb2
            except ImportError as e:
                log_exit(f'{e}\nprotobuf package is missing or too old. Please install it like ' +
                         '`pip install protobuf==4.21`.')
        return ProtoFileReportLib._report_sample_pb2

    def __init__(self, native_lib_path: Optional[str] = None):
        self._lib = _load_native_libsimpleperf_report(native_lib_path)

        self._create_report_utils_func = self._lib.ReportUtils_Create
        self._create_report_utils_func.restype = ct.POINTER(ReportUtilsStructure)

        self._destroy_report_utils_func = self._lib.ReportUtils_Destroy
        self._destroy_report_utils_func.argtypes = [ct.POINTER(ReportUtilsStructure)]

        self._add_proguard_mapping_file_func = self._lib.ReportUtils_AddProguardMappingFile
        self._add_proguard_mapping_file_func.restype = ct.c_bool
        self._add_proguard_mapping_file_func.argtypes = [
            ct.POINTER(ReportUtilsStructure), ct.c_char_p]

        self._de_obfuscate_java_methods_func = self._lib.ReportUtils_DeObfuscateJavaMethods
        self._de_obfuscate_java_methods_func.restype = ct.c_bool
        self._de_obfuscate_java_methods_func.argtypes = [
            ct.POINTER(ReportUtilsStructure), ct.c_char_p, ct.c_char_p, ct.c_size_t]

        # original_name is an output parameter, for _DeobfuscateJavaMethods_c.
        self._original_name_buf = ct.create_string_buffer(4096)

        self._instance = self._create_report_utils_func()
        _check(not _is_null(self._instance), 'Failed to create ReportUtil instance')

        self.record_file = None
        self.report_sample_pb2 = ProtoFileReportLib.get_report_sample_pb2()
        self.records: List[self.report_sample_pb2.Record] = []
        self.record_index = -1
        self.files: List[self.report_sample_pb2.File] = []
        self.thread_map: Dict[int, self.report_sample_pb2.Thread] = {}
        self.meta_info: Optional[self.report_sample_pb2.MetaInfo] = None
        self.fake_mapping_starts = []
        self.sample_queue: List[self.report_sample_pb2.Sample] = collections.deque()
        self.trace_offcpu_mode = None
        # mapping from thread id to the last off-cpu sample in the thread
        self.offcpu_samples = {}
        self.has_proguard_mapping = False

        if Log.initialized:
            level: int = Log.logger.getEffectiveLevel()
            self.SetLogSeverity(Log.get_level_name(level))

    def Close(self):
        """Releases the native report_util instance."""
        if self._instance:
            self._destroy_report_utils_func(self._instance)
            self._instance = None

    def SetReportOptions(self, options: ReportLibOptions):
        """ Set report options in one call. """
        SetReportOptionsForReportLib(self, options)

    def SetLogSeverity(self, log_level: str):
        pass

    def SetSymfs(self, symfs_dir: str):
        pass

    def SetRecordFile(self, record_file: str):
        self.record_file = record_file
        with open(record_file, 'rb') as fh:
            data = fh.read()
        _check(data[:10] == b'SIMPLEPERF', f'magic number mismatch: {data[:10]}')
        version = struct.unpack('<H', data[10:12])[0]
        _check(version == 1, f'version mismatch: {version}')
        i = 12
        while i < len(data):
            _check(i + 4 <= len(data), 'data format error')
            size = struct.unpack('<I', data[i:i + 4])[0]
            if size == 0:
                break
            i += 4
            _check(i + size <= len(data), 'data format error')
            record = self.report_sample_pb2.Record()
            record.ParseFromString(data[i: i + size])
            i += size
            if record.HasField('sample') or record.HasField('context_switch'):
                self.records.append(record)
            elif record.HasField('file'):
                self.files.append(record.file)
            elif record.HasField('thread'):
                self.thread_map[record.thread.thread_id] = record.thread
            elif record.HasField('meta_info'):
                self.meta_info = record.meta_info
                if self.meta_info.trace_offcpu:
                    self.trace_offcpu_mode = 'mixed-on-off-cpu'
        fake_mapping_start = 0
        for file in self.files:
            self.fake_mapping_starts.append(fake_mapping_start)
            fake_mapping_start += len(file.symbol) + 1

    def AddProguardMappingFile(self, mapping_file: Union[str, Path]) -> None:
        """Add a Proguard mapping file to de-obfuscate method names.

        This method reads a Proguard mapping file and stores the de-obfuscation
        information. This information is then used by the `_DeObfuscateJavaMethods`
        method to translate obfuscated Java method names back to their original
        names.

        Args:
            mapping_file: The path to the Proguard mapping file. This can be
                either a string or a Path object.

        Raises:
            ValueError: If the mapping file cannot be added.
        """
        if not self._add_proguard_mapping_file_func(self._instance, _char_pt(str(mapping_file))):
            raise ValueError(f'failed to add proguard mapping file: {mapping_file}')
        self.has_proguard_mapping = True

    def _DeObfuscateJavaMethods(self, obfuscated_name: str) -> str:
        """De-obfuscates a Java method name using the Proguard mapping file.

        This method takes an obfuscated Java method name and, if a Proguard
        mapping file has been provided, attempts to find the original
        (de-obfuscated) name. If no mapping is found, or if no mapping file has
        been loaded, the original obfuscated name is returned.

        Args:
            obfuscated_name: The obfuscated Java method name to de-obfuscate.

        Returns:
            The de-obfuscated method name, or the original name if no mapping
            is found.
        """
        result = self._de_obfuscate_java_methods_func(self._instance, _char_pt(obfuscated_name),
                                                      self._original_name_buf,
                                                      len(self._original_name_buf))
        if result:
            return bytes_to_str(self._original_name_buf.value)
        return obfuscated_name

    def ShowIpForUnknownSymbol(self):
        pass

    def ShowArtFrames(self, show: bool = True):
        raise NotImplementedError(
            'Showing art frames are not implemented for report_sample profiles')

    def RemoveMethod(self, method_name_regex: str):
        """ Remove methods with name containing method_name_regex. """
        raise NotImplementedError("Removing method isn't implemented for report_sample profiles")

    def SetSampleFilter(self, filters: List[str]):
        raise NotImplementedError('sample filters are not implemented for report_sample profiles')

    def GetSupportedTraceOffCpuModes(self) -> List[str]:
        """ Get trace-offcpu modes supported by the recording file. It should be called after
            SetRecordFile(). The modes are only available for profiles recorded with --trace-offcpu
            option. All possible modes are:
              on-cpu:           report on-cpu samples with period representing time spent on cpu
              off-cpu:          report off-cpu samples with period representing time spent off cpu
              on-off-cpu:       report both on-cpu samples and off-cpu samples, which can be split
                                by event name.
              mixed-on-off-cpu: report on-cpu and off-cpu samples under the same event name.
        """
        _check(self.meta_info,
               'GetSupportedTraceOffCpuModes() should be called after SetRecordFile()')
        if self.meta_info.trace_offcpu:
            return ['on-cpu', 'off-cpu', 'on-off-cpu', 'mixed-on-off-cpu']
        return []

    def SetTraceOffCpuMode(self, mode: str):
        """ Set trace-offcpu mode. It should be called after SetRecordFile().
        """
        _check(mode in ['on-cpu', 'off-cpu', 'on-off-cpu', 'mixed-on-off-cpu'], 'invalide mode')
        # Don't check if mode is in self.GetSupportedTraceOffCpuModes(). Because the profile may
        # be generated by an old simpleperf.
        self.trace_offcpu_mode = mode

    def AggregateThreads(self, thread_name_regex_list: List[str]):
        """ Given a list of thread name regex, threads with names matching the same regex are merged
            into one thread. As a result, samples from different threads (like a thread pool) can be
            shown in one flamegraph.
        """
        raise NotImplementedError(
            'Aggregating threads are not implemented for report_sample profiles')

    def GetNextSample(self) -> Optional[ProtoSample]:
        if self.sample_queue:
            self.sample_queue.popleft()
        while not self.sample_queue:
            self.record_index += 1
            if self.record_index >= len(self.records):
                break
            record = self.records[self.record_index]
            if record.HasField('sample'):
                self._process_sample_record(record.sample)
            elif record.HasField('context_switch'):
                self._process_context_switch(record.context_switch)
        return self.GetCurrentSample()

    def _process_sample_record(self, sample) -> None:
        if not self.trace_offcpu_mode:
            self._add_to_sample_queue(sample)
            return
        event_name = self._get_event_name(sample.event_type_id)
        is_offcpu = 'sched_switch' in event_name

        if self.trace_offcpu_mode == 'on-cpu':
            if not is_offcpu:
                self._add_to_sample_queue(sample)
            return

        if prev_offcpu_sample := self.offcpu_samples.get(sample.thread_id):
            # If there is a previous off-cpu sample, update its period.
            prev_offcpu_sample.event_count = max(sample.time - prev_offcpu_sample.time, 1)
            self._add_to_sample_queue(prev_offcpu_sample)

        if is_offcpu:
            self.offcpu_samples[sample.thread_id] = sample
        else:
            self.offcpu_samples[sample.thread_id] = None
            if self.trace_offcpu_mode in ('on-off-cpu', 'mixed-on-off-cpu'):
                self._add_to_sample_queue(sample)

    def _process_context_switch(self, context_switch) -> None:
        if not context_switch.switch_on:
            return
        if prev_offcpu_sample := self.offcpu_samples.get(context_switch.thread_id):
            prev_offcpu_sample.event_count = max(context_switch.time - prev_offcpu_sample.time, 1)
            self.offcpu_samples[context_switch.thread_id] = None
            self._add_to_sample_queue(prev_offcpu_sample)

    def _add_to_sample_queue(self, sample) -> None:
        self.sample_queue.append(sample)

    def GetCurrentSample(self) -> Optional[ProtoSample]:
        if not self.sample_queue:
            return None
        sample = self.sample_queue[0]
        thread = self.thread_map[sample.thread_id]
        ip = sample.callchain[0].vaddr_in_file if sample.callchain else 0
        return ProtoSample(
            ip=ip, pid=thread.process_id, tid=thread.thread_id, thread_comm=thread.thread_name,
            time=sample.time, in_kernel=False, cpu=0, period=sample.event_count)

    def GetEventOfCurrentSample(self) -> ProtoEvent:
        sample = self.sample_queue[0]
        event_type_id = 0 if self.trace_offcpu_mode == 'mixed-on-off-cpu' else sample.event_type_id
        event_name = self._get_event_name(event_type_id)
        return ProtoEvent(name=event_name, tracing_data_format=None)

    def _get_event_name(self, event_type_id: int) -> str:
        return self.meta_info.event_type[event_type_id]

    def GetSymbolOfCurrentSample(self) -> ProtoSymbol:
        sample = self.sample_queue[0]
        node = sample.callchain[0]
        return self._build_symbol(node)

    def GetCallChainOfCurrentSample(self) -> ProtoCallChain:
        entries = []
        sample = self.sample_queue[0]
        for node in sample.callchain[1:]:
            symbol = self._build_symbol(node)
            ip = node.vaddr_in_file
            entries.append(ProtoCallChainEntry(ip=ip, symbol=symbol))
        return ProtoCallChain(nr=len(entries), entries=entries)

    def _build_symbol(self, node) -> ProtoSymbol:
        file = self.files[node.file_id]
        if node.symbol_id == -1:
            symbol_name = 'unknown'
            fake_symbol_addr = self.fake_mapping_starts[node.file_id] + len(file.symbol)
            fake_symbol_pgoff = 0
        else:
            symbol_name = file.symbol[node.symbol_id]
            if self.has_proguard_mapping:
                symbol_name = self._DeObfuscateJavaMethods(symbol_name)
            fake_symbol_addr = self.fake_mapping_starts[node.file_id] = node.symbol_id + 1
            fake_symbol_pgoff = node.symbol_id + 1
        mapping = ProtoMapping(fake_symbol_addr, 1, fake_symbol_pgoff)
        return ProtoSymbol(dso_name=file.path, vaddr_in_file=node.vaddr_in_file,
                           symbol_name=symbol_name, symbol_addr=0, symbol_len=1, mapping=[mapping])

    def GetBuildIdForPath(self, path: str) -> str:
        return ''

    def GetRecordCmd(self) -> str:
        return ''

    def GetArch(self) -> str:
        return ''

    def ConvertPerfTimeToHWTime(self, timestamp: int) -> int:
        """Convert perf timestamp to hardware timestamp (e.g. ETM timestamp)."""
        raise NotImplementedError(
            'ConvertPerfTimeToHWTime is not implemented for report_sample profiles')

    def ConvertHWTimeToPerfTime(self, timestamp: int) -> int:
        """Convert hardware timestamp (e.g. ETM timestamp) to perf timestamp."""
        raise NotImplementedError(
            'ConvertHWTimeToPerfTime is not implemented for report_sample profiles')

    def MetaInfo(self) -> Dict[str, str]:
        return {}


def GetReportLib(record_file: str) -> Union[ReportLib, ProtoFileReportLib]:
    if ProtoFileReportLib.is_supported_format(Path(record_file)):
        lib = ProtoFileReportLib()
    else:
        lib = ReportLib()

    lib.SetRecordFile(record_file)
    return lib
