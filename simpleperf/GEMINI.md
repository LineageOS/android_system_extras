# GEMINI.md for Simpleperf

Simpleperf is a native CPU profiling tool for Android. This file provides
guidance for Gemini to navigate and understand the codebase.

## Project Overview

Simpleperf consists of a C++ executable (`simpleperf`), a set of Python scripts
for recording and reporting, and APIs (C++, Java, Rust) for application
integration.

-   **Record on Device:** `simpleperf record` or `app_profiler.py` collects data
    on an Android device.
-   **Report on Host:** `simpleperf report`, `report.py`, or `report_html.py`
    processes the data on a Linux/Mac/Windows host.

## Key Directories

-   `cmd_*.cpp`, `cmd_*.h`: Implementation of `simpleperf` commands (e.g.,
    `record`, `report`, `stat`).
-   `scripts/`: Python scripts for end-to-end profiling workflows.
-   `app_api/`, `rust/`: APIs for apps to control profiling.
-   `doc/`: Comprehensive documentation. Start with `doc/README.md`.
-   `include/`: Public headers.
-   `testdata/`: Data used for testing.
-   `nonlinux_support/`: Code to support building simpleperf on non-Linux hosts.

## Core Components

-   **Event Handling:** `event_type.cpp`, `event_selection_set.cpp`,
    `event_fd.cpp`.
-   **Data Recording:** `cmd_record.cpp`, `record_file_writer.cpp`,
    `RecordReadThread.cpp`.
-   **Data Reporting:** `cmd_report.cpp`, `record_file_reader.cpp`,
    `report_lib_interface.cpp`.
-   **Unwinding:** `OfflineUnwinder.cpp` (using `libunwindstack`),
    `ETMDecoder.cpp`.
-   **DSO/Symbols:** `dso.cpp`, `read_elf.cpp`, `read_apk.cpp`.

## Guidance for Gemini

### Code Style

-   **C++:** Adheres to standard Android C++ conventions.
-   **Python:** Use 4 spaces for indentation. Use `autopep8 --max-line-length
    100 --in-place <script.py>` for formatting.

### Common Tasks

-   **Adding a Command:** Implement in a new `cmd_*.cpp` file, inheriting from
    `Command` (see `command.h`). Register it in `command.cpp`.
-   **Modifying Recording Logic:** Focus on `cmd_record.cpp` and
    `event_selection_set.cpp`.
-   **Updating Python Scripts:** Scripts often rely on
    `simpleperf_report_lib.py` and `simpleperf_utils.py`.

### Build & Test

-   **Build:** Controlled by `Android.bp`. Support for Linux, Darwin, and
    Windows hosts.
-   **C++ Tests:** `*_test.cpp` files. Run via `atest simpleperf_unit_test` when
    in an Android build environment.
-   **Python Tests:** Located in `scripts/test/`. Run via `python3
    scripts/test/test.py`.

### Documentation Mandates

-   **New Commands:** Document in `doc/executable_commands_reference.md`.
-   **New Scripts:** Document in `doc/scripts_reference.md`.

## Custom Skills

This project provides specialized expert skills located in the `vendor/unbundled_google/tools/gemini-utils/skills/experimental/simpleperf/`
directory. These skills provide expert knowledge and standardized workflows for
common Simpleperf tasks, complementing the high-level codebase map provided by
`GEMINI.md`.

### Available Skills

-   **simpleperf-assistant**: Expert Android Performance Engineer for profiling
    applications and native processes. Use when identifying CPU bottlenecks,
    cache issues, or tracing off-CPU time.
-   **simpleperf-fuzzer-cpp-patcher**: Specialized architect for fixing
    fuzzer-reported bugs, performing root cause analysis, and implementing
    secure C++ patches.

### Using Skills Effectively

Skills are activated automatically when your request matches their description
(e.g., using terms like "profile", "repro", or "fuzzer crash"). - **Persona
Shift**: When active, the model will follow stricter engineering standards (like
mandatory RAII) and specific report formats. - **Interaction**: Skills may ask
for a "Proceed" signal before performing critical actions on a device.

### Installation & Management

To install these skills for your workspace, run: ```bash

# Replace <path_to_gemini> with your gemini executable path

<path_to_gemini> skills link --scope workspace vendor/unbundled_google/tools/gemini-utils/skills/experimental/simpleperf/simpleperf-assistant.skill
 <path_to_gemini> skills link --scope workspace
vendor/unbundled_google/tools/gemini-utils/skills/experimental/simpleperf/simpleperf-fuzzer-cpp-patcher.skill  ```-
**Activate**: Run`/skills reload`in your interactive session after
installation. - **Verify**: Run`/skills list`to see active skills. -
**Details**: Run`/skills info <name>` for more information.

## Key Symbols

-   `Command`: Base class for all simpleperf commands (`command.h`).
-   `RecordFileReader`/`RecordFileWriter`: Handlers for the perf profiling data
    format (`record_file.h`).
-   `ThreadTree`: Manages process/thread information during reporting
    (`thread_tree.h`).
-   `Dso`: Represents a Dynamic Shared Object (ELF, APK, etc.) (`dso.h`).
