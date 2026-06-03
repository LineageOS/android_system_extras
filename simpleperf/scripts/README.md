# Simpleperf Python Scripts

This directory contains Python scripts for processing simpleperf data,
generating reports, and converting profiles to formats like pprof.

## Setup

The scripts depend on the Python protobuf library, and assume it's been
installed.

```shell
pip install -r requirements.txt
# or
pip install protobuf
```

Alternatively, you can use a virtual environment and include the necessary paths
from the Android source tree.

```shell
# Create a virtual environment
python3 -m venv venv
source venv/bin/activate

# Install dependencies
pip install -r requirements.txt

# Add simpleperf scripts to PYTHONPATH
export PYTHONPATH=$PYTHONPATH:$ANDROID_BUILD_TOP/system/extras/simpleperf/scripts
```

## Testing Setup

If you want to use `test.py` you can use `setup_test_env.py` to create a virtual
env, install all dependencies and setup the PYTHONPATH.

Note for Windows you may need to turn off the alias that tries to install python.
You can do that in the setting section "Manage app execution aliases" look for
App installer for Python.

```shell
python3 ./test/setup_test_env.py
```

Then activate the virtual environment and set `PYTHONPATH` using the commands printed by the script.

## Capturing Kernel Symbols

To ensure kernel symbols are captured in your profiles, you must disable certain
security restrictions on the device before running simpleperf:

```bash
adb root
adb shell setprop security.perf_harden 0
adb shell "echo 0 > /proc/sys/kernel/kptr_restrict"
```

## Generating Symbolized pprof Profiles

To generate a pprof profile with symbols from your local build, use the `pprof`
tool and provide the path to unstripped binaries via `PPROF_BINARY_PATH`.

```bash
# Example: Generate a flamegraph URL from perf.data
PPROF_BINARY_PATH=out/target/product/<device>/symbols/system/lib64:out/target/product/<device>/symbols/apex/com.android.runtime/lib64/bionic \
pprof -flame perf.data
```

Note: Ensure that the `perf.data` was collected from a build that matches the
symbols in your `out/` directory (matching Build IDs).

## Automated Symbol Collection

You can use `binary_cache_builder.py` to automatically pull relevant binaries
and `kallsyms` from the device into a local `binary_cache` directory for easier
reporting.

```bash
python3 binary_cache_builder.py -lib out/target/product/<device>/symbols -i perf.data
```

## Running Tests

You can run the Python tests for simpleperf scripts using `atest`.

### Via atest

To run Python script tests in the Android build environment:

```shell
atest simpleperf_report_test_scripts
```

#### Via Host Python (To test features with external dependencies)

If a test requires external dependencies (like `bokeh` for `purgatorio_test`),
you should run it directly on your host machine. We provide a script to set up a
virtual environment and install dependencies:

1.  Set up environment (installs dependencies and sets `PYTHONPATH`):

```shell
python3 test/setup_test_env.py
```

Then activate the virtual environment and set `PYTHONPATH` using the commands printed by the script.

*Note: You can use `python3 test/setup_test_env.py clean` to reset the virtual
environment.*

2.  Run tests directly with Python:

```shell
python3 test/purgatorio_test.py
```
