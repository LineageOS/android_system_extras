# Simpleperf Runtests

This directory contains integration tests for simpleperf. Tests are automated
via a Python runner that records profiles, generates reports, and validates them
against expected results.

## Key Files

-   **`runtest.py`**: The test runner script. It automates recording, reporting,
    and result validation.
-   **`runtest.conf`**: XML configuration file defining tests, executables, and
    expected profiling results (overhead, callgraphs, etc.).

## Prerequisites

Before running tests, ensure `simpleperf` and the test binaries are built for
your target (host or device).

```bash
source build/envsetup.sh
lunch <target>
m simpleperf # Plus any specific simpleperf_runtest_* binaries
```

## Running Tests

Use `runtest.py` to execute tests. It supports both host (Linux x86) and Android
devices.

```bash
# Run all tests on host
python3 runtest.py --host

# Run specific tests on device with callgraph validation
python3 runtest.py --device --callgraph --test one_function,two_functions

# Run 64-bit tests only
python3 runtest.py --device --64bit
```

### Runner Options

-   `--host` / `--device`: Target environment.
-   `--64bit` / `--32bit`: Filter target architecture.
-   `--callgraph`: Enable callgraph recording and validation.
-   `--test <names>`: Comma-separated list of test names to run.

## Adding a New Test

1.  **Create C++ Source**: Add a `.cpp` file (e.g., `my_test.cpp`) that performs
    the workload to be profiled.
2.  **Update `Android.bp`**: Add a `cc_binary` with `defaults:
    ["simpleperf_runtest_defaults"]`.
3.  **Configure `runtest.conf`**: Add a `<test>` entry defining the executable
    and expectations.

### `runtest.conf` Requirements

-   `<symbol_overhead>`: Checks "Self" overhead of a symbol.
-   `<symbol_children_overhead>`: Checks "Children" overhead (self + callees).
-   `<symbol_callgraph_relation>`: Validates call tree structure.

Example entry:

```xml
<test name="my_test">
  <executable name="simpleperf_runtest_my_test"/>
  <symbol_overhead>
    <symbol name="MyFunction()" min="40" max="60"/>
  </symbol_overhead>
</test>
```
