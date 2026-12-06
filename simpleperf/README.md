# Simpleperf

Android Studio includes a graphical frontend to Simpleperf, documented in
[Inspect CPU activity with CPU Profiler](https://developer.android.com/studio/profile/cpu-profiler).
Most users will prefer to use that instead of using Simpleperf directly.

If you prefer to use the command line, Simpleperf is a versatile command-line
CPU profiling tool included in the NDK for Mac, Linux, and Windows.

This file contains documentation for simpleperf maintainers.

There is also [user documentation](doc/README.md).

## Updating the prebuilts in system/extras/simpleperf

Find the latest green build of simpleperf targets in
`ab/git_main-without-vendor`. Once you have the build id (a 7-digit number) and
the build is complete, run the update script from within the
`system/extras/simpleperf` directory:

```sh
$ ./scripts/update.py --build <build id>
```

This will create a new change that you can `repo upload`, then approve and
submit as normal.

For testing, we usually only run python host tests as below:

```sh
$ ./scripts/test/test.py --only-host-test
```

To test all scripts, please use Python 3.8+ and install the following packages:

```sh
$ pip install -r scripts/test/requirements.txt
# or
$ pip install bokeh jinja2 pandas protobuf texttable
```

Or you can use `setup_test_env.py` to setup the test environment.

```sh
$ python3 scripts/test/setup_test_env.py
```

Then activate the virtual environment and set `PYTHONPATH` using the commands printed by the script.

## Updating the prebuilts in prebuilts/simpleperf (for NDK)

Note on BCID: Every artifact needs a `file_path.intoto.jsonl`. This file can be found in
[here](https://android-build.corp.google.com/build_explorer/artifacts_list/15708531/simpleperf_linux_arm64-trunk_staging/latest/)
you just need to rename it from `multiple.intoto.jsonl` to `<path_to_artifact>/<artifact_name>.intoto.jsonl`

Find the latest green build of simpleperf targets in
`ab/git_main-without-vendor`.

```sh
$ mkdir main-ndk && cd main-ndk
$ REPO_ALLOW_SHALLOW=0 repo init -c -u sso://googleplex-android/platform/manifest \
    -b main-ndk --use-superproject --partial-clone --clone-filter=blob:limit=10k && \
   repo sync -c -j32 && /google/bin/releases/repomon/repomon.par install -y $PWD
$ ./update --build <build id>
```

```sh
# You need to use git for testing Windows.
$ git clone https://googleplex-android.googlesource.com/platform/prebuilts/simpleperf
$ cd simpleperf
```

Then manually edit `ChangeLog` or use Gemini to generate it. This will create a
new change that we can upload for review.

```sh
$ repo upload .
```

```sh
# If you are working on Windows
$ git push origin HEAD:refs/for/main
```

For testing, we verify that the scripts run on Darwin, Linux, and Windows for
Android versions from Q to the current release in four steps:

1.  Test on Android emulators running on a Linux x86_64 host. You should use the
    [Android Command-line tools](https://developer.android.com/tools) to
    download and run prebuilt images.

```sh
$ ./test/test.py -d <devices> -r 3
```

The scripts support Android Q and above. Since testing older versions is easier
on emulators, we only test Android Q on them.

Currently, emulator tests may experience cleanup issues, which can cause them to
fail or take longer to run. There are also a few known test failures that are
being investigated.

1.  Test on Android devices connected to a Linux x86_64 host.

```sh
$ ./test/test.py -d <devices> -r 3
```

1.  Test on an Android device connected to a Darwin x86_64 host.

```sh
$ ./test/test.py -d <devices> -r 1
```

1.  Test on an Android device connected to a Windows x86_64 host.

```sh
$ ./test/test.py -d <devices> -r 1
```

To check simpleperf contents released in NDK, we can build the NDK package in an
NDK branch.

```sh
$ repo init -u persistent-https://android.git.corp.google.com/platform/manifest -b master-ndk
$ repo sync
$ ndk/checkbuild.py --package --system linux --module simpleperf
```

The NDK package is generated in the `out/` directory.

After merging the prebuilt update, the CL can be cherry-picked to NDK release
branches.
