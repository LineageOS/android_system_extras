# AGENTS.md for Simpleperf

Simpleperf is a native CPU profiling tool for Android. This file provides
guidance for AI agents to navigate and understand the codebase.

## Project Overview

Simpleperf consists of a C++ executable (`simpleperf`), a set of Python scripts
for recording and reporting, and APIs (C++, Java, Rust) for application
integration.

-   **Record on Device:** `simpleperf record` or `app_profiler.py` collects data
    on an Android device.
-   **Report on Host:** `simpleperf report`, `report.py`, or `report_html.py`
    processes the data on a Linux/Mac/Windows host.

## Key Directories

-   [`cmd_*.cpp`](.), [`cmd_*.h`](.): Implementation of `simpleperf` commands (e.g.,
    `record`, `report`, `stat`).
-   [`scripts/`](scripts/): Python scripts for end-to-end profiling workflows.
-   [`app_api/`](app_api/), [`rust/`](rust/): APIs for apps to control profiling.
-   [`doc/`](doc/): Comprehensive documentation. Start with [`doc/README.md`](doc/README.md).
-   [`include/`](include/): Public headers.
-   [`testdata/`](testdata/): Data used for testing.
-   [`nonlinux_support/`](nonlinux_support/): Code to support building simpleperf on non-Linux hosts.

## Core Components

-   **Event Handling:** [`event_type.cpp`](event_type.cpp), [`event_selection_set.cpp`](event_selection_set.cpp),
    [`event_fd.cpp`](event_fd.cpp).
-   **Data Recording:** [`cmd_record.cpp`](cmd_record.cpp), [`record_file_writer.cpp`](record_file_writer.cpp),
    [`RecordReadThread.cpp`](RecordReadThread.cpp).
-   **Data Reporting:** [`cmd_report.cpp`](cmd_report.cpp), [`record_file_reader.cpp`](record_file_reader.cpp),
    [`report_lib_interface.cpp`](report_lib_interface.cpp).
-   **Unwinding:** [`OfflineUnwinder.cpp`](OfflineUnwinder.cpp) (using `libunwindstack`),
    [`ETMDecoder.cpp`](ETMDecoder.cpp).
-   **DSO/Symbols:** [`dso.cpp`](dso.cpp), [`read_elf.cpp`](read_elf.cpp), [`read_apk.cpp`](read_apk.cpp).

## Guidance for Agents

### Code Style

-   **C++:** Adheres to standard Android C++ conventions.
-   **Python:** Use 4 spaces for indentation. Use `autopep8 --max-line-length
    100 --in-place <script.py>` for formatting.

### Common Tasks

-   **Adding a Command:** Implement in a new `cmd_*.cpp` file, inheriting from
    [`Command`](command.h) (see [`command.h`](command.h)). Register it in [`command.cpp`](command.cpp).
-   **Modifying Recording Logic:** Focus on [`cmd_record.cpp`](cmd_record.cpp) and
    [`event_selection_set.cpp`](event_selection_set.cpp).
-   **Updating Python Scripts:** Scripts often rely on
    [`simpleperf_report_lib.py`](scripts/simpleperf_report_lib.py) and [`simpleperf_utils.py`](scripts/simpleperf_utils.py).

### Build & Test

-   **MANDATORY Build Rule:** All builds MUST be executed strictly using the `build_sdk` tool (e.g., `build_sdk build '{"targets": ["simpleperf"]}'`).
-   **Persistent Environment:** If `$TARGET_PRODUCT` is not set, you MUST initialize a persistent terminal (`RunPersistent: true`) and run `source build/envsetup.sh && lunch <target>`.
-   **Build Config:** Controlled by [`Android.bp`](Android.bp). Support for Linux, Darwin, and Windows hosts.
-   **C++ Tests:** `*_test.cpp` files. Run via `atest simpleperf_unit_test` when
    in an Android build environment (ensure code is built and synced first).
-   **Python Tests:** Located in [`scripts/test/`](scripts/test/). Run via `python3 scripts/test/test.py`.

### Documentation Mandates

-   **New Commands:** Document in [`doc/executable_commands_reference.md`](doc/executable_commands_reference.md).
-   **New Scripts:** Document in [`doc/scripts_reference.md`](doc/scripts_reference.md).
-   **Documentation Synchronization:** Staged source file changes (`.cpp`, `.h`, `.py`) MUST be accompanied by updates to documentation (`README.md`, `AGENTS.md`, or `GEMINI.md`). You MUST invoke the `agent-doc-sync-gate` skill to verify parity before submitting code changes.

### Code Coverage Mandates

-   **100% Coverage:** All CLs must have 100% code coverage.

## Custom Skills

This project provides specialized expert skills located in the
[`vendor/unbundled_google/tools/gemini-utils/skills/simpleperf/`](../../../vendor/unbundled_google/tools/gemini-utils/skills/simpleperf/) directory. These skills provide
expert knowledge and standardized workflows for common Simpleperf tasks,
complementing the high-level codebase map provided by `AGENTS.md`.

### Available Skills

-   **simpleperf-assistant**: Expert Android Performance Engineer for profiling
    applications and native processes. Use when identifying CPU bottlenecks,
    cache issues, or tracing off-CPU time.
-   **simpleperf-fuzzer-cpp-patcher**: Specialized architect for fixing
    fuzzer-reported bugs, performing root cause analysis, and implementing
    secure C++ patches.
-   **agent-doc-sync-gate**: Validates synchronization between functional code changes and documentation (`README.md`, `AGENTS.md`, or `GEMINI.md`).

### Using Skills Effectively

Skills are activated automatically when your request matches their description
(e.g., using terms like "profile", "repro", or "fuzzer crash").

-   **Persona Shift**: When active, the model will follow stricter engineering
    standards (like mandatory RAII) and specific report formats.
-   **Interaction**: Skills may ask for a "Proceed" signal before performing
    critical actions on a device.

### Installation & Management

To install these skills for your workspace, run:

```bash
# Replace <path_to_gemini> with your gemini executable path
<path_to_gemini> skills link --scope workspace $ANDROID_BUILD_TOP/vendor/unbundled_google/tools/gemini-utils/skills/simpleperf/simpleperf-assistant
<path_to_gemini> skills link --scope workspace $ANDROID_BUILD_TOP/vendor/unbundled_google/tools/gemini-utils/skills/simpleperf/simpleperf_fuzzer_cpp_patcher
<path_to_gemini> skills link --scope workspace $ANDROID_BUILD_TOP/vendor/unbundled_google/tools/gemini-utils/skills/agent_doc_sync_gate
```

-   **Activate**: Run `/skills reload` in your interactive session after installation.
-   **Verify**: Run `/skills list` to see active skills.
-   **Details**: Run `/skills info <name>` for more information.

## Key Symbols

-   [`Command`](command.h): Base class for all simpleperf commands ([`command.h`](command.h)).
-   [`RecordFileReader`](record_file.h)/[`RecordFileWriter`](record_file.h): Handlers for the perf profiling data format ([`record_file.h`](record_file.h)).
-   [`ThreadTree`](thread_tree.h): Manages process/thread information during reporting ([`thread_tree.h`](thread_tree.h)).
-   [`Dso`](dso.h): Represents a Dynamic Shared Object (ELF, APK, etc.) ([`dso.h`](dso.h)).
