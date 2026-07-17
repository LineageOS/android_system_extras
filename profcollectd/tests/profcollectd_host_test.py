#!/usr/bin/env python3
# Copyright 2026 The Android Open Source Project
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

from contextlib import contextmanager
import datetime
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import unittest
import uuid
import zipfile

DUMP_PROFILE = os.environ.get("DUMP_PROFILE") == "1"
ASSERT_NO_AVC = os.environ.get("ASSERT_NO_AVC") == "1"
NO_SYNC_BINARIES = os.environ.get("NO_SYNC_BINARIES") == "1"
TEST_USER_ID = int(os.environ.get("TEST_USER_ID", "0"))

TRACE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/trace"
PROFILE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/output"
REPORT_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/report"


class ProfcollectdHostTest(unittest.TestCase):

  def setUp(self):
    self.serial = os.environ.get("ANDROID_SERIAL")
    self.assertIsNotNone(self.serial, "ANDROID_SERIAL env var is not set")
    self.adb_prefix = ["adb", "-s", self.serial]
    self.product_out = os.environ.get("ANDROID_PRODUCT_OUT")

    # Run adb root first
    print("Running adb root...")
    self.run_adb(["root"])

    # Switch user if needed
    self.initial_user = self.run_adb(
        ["shell", "am", "get-current-user"]
    ).stdout.strip()
    if self.initial_user != str(TEST_USER_ID):
      print(f"Switching user to {TEST_USER_ID}...")
      self.run_adb(["shell", "am", "switch-user", str(TEST_USER_ID)])
      time.sleep(5)

    # Wake up and unlock device
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    self.run_adb(["shell", "wm", "dismiss-keyguard"])

    # Clear logcat
    self.run_adb(["logcat", "-c"])

    # Stop daemon
    print("Stopping profcollectd...")
    self.run_adb(["shell", "stop", "profcollectd"], check=False)

    # Sync binaries
    self.sync_binaries()

    # Start daemon
    print("Starting profcollectd...")
    self.run_adb(["shell", "start", "profcollectd"])
    time.sleep(2)

    # Check if running
    ps_result = self.run_adb(["shell", "ps", "-A"])
    self.assertIn(
        "profcollectd", ps_result.stdout, "profcollectd process not found"
    )

    # Clear old traces and profiles for test user
    is_debuggable_res = self.run_adb(["shell", "getprop", "ro.debuggable"])
    self.is_debuggable = is_debuggable_res.stdout.strip() == "1"
    self.report_dir = (
        "/data/misc/profcollectd/report" if self.is_debuggable else REPORT_DIR
    )

    self.clear_data()

  def clear_data(self):
    print(f"Clearing old data for user {TEST_USER_ID}...")
    self.run_adb(["shell", "rm", "-rf", f"{TRACE_DIR}/*"])
    self.run_adb(["shell", "rm", "-f", f"{PROFILE_DIR}/*.data"])
    self.run_adb(["shell", "rm", "-f", f"{self.report_dir}/*.zip"])

  def get_expired_report_filename(self):
    # 15 days ago in 100-ns intervals since 1582
    intervals = int((time.time() - 15 * 24 * 3600 + 12219292800) * 10000000)
    time_low = intervals & 0xFFFFFFFF
    time_mid = (intervals >> 32) & 0xFFFF
    time_hi = (intervals >> 48) & 0x0FFF
    time_hi_and_version = time_hi | 0x1000
    u = uuid.UUID(
        fields=(
            time_low,
            time_mid,
            time_hi_and_version,
            0x80,
            0x00,
            0x123456789ABC,
        )
    )
    return str(u)

  @contextmanager
  def system_workload(self):
    print("Waking up screen and generating background UI workload...")
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    self.run_adb(["shell", "wm", "dismiss-keyguard"])
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_HOME"])
    # Warm up SystemUI rendering first
    self.run_adb(["shell", "cmd", "statusbar", "expand-notifications"])
    time.sleep(0.2)
    self.run_adb(["shell", "cmd", "statusbar", "collapse"])
    # Launch background activity loop during the trace
    self.run_adb([
        "shell",
        (
            "( for i in $(seq 15); do cmd statusbar expand-notifications;"
            " dumpsys activity > /dev/null; cmd statusbar collapse; sleep 0.2;"
            " done ) < /dev/null > /dev/null 2>&1 &"
        ),
    ])
    try:
      yield
    finally:
      self.run_adb(["shell", "pkill", "-f", "cmd statusbar"], check=False)
      self.run_adb(["shell", "cmd", "statusbar", "collapse"], check=False)

  @contextmanager
  def app_workload(self, package_name, start_args):
    print("Waking up screen...")
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    self.run_adb(["shell", "wm", "dismiss-keyguard"])
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_HOME"])

    print(f"Starting {package_name}...")
    self.run_adb(
        ["shell", "am", "start", "--user", str(TEST_USER_ID)] + start_args
    )
    time.sleep(1)

    # Start DPAD loop in background to generate activity
    self.run_adb([
        "shell",
        (
            "( for i in $(seq 20); do input keyevent KEYCODE_DPAD_DOWN; sleep"
            " 0.2; done ) < /dev/null > /dev/null 2>&1 &"
        ),
    ])
    try:
      yield
    finally:
      print(f"Stopping {package_name}...")
      self.run_adb(
          [
              "shell",
              "am",
              "force-stop",
              "--user",
              str(TEST_USER_ID),
              package_name,
          ],
          check=False,
      )
      self.run_adb(["shell", "pkill", "-f", "input keyevent"], check=False)

  def tearDown(self):
    self.run_adb(["shell", "pkill", "-f", "cmd statusbar"], check=False)
    self.run_adb(["shell", "cmd", "statusbar", "collapse"], check=False)
    self.run_adb(["shell", "pkill", "-f", "input keyevent"], check=False)
    self.run_adb(
        [
            "shell",
            "am",
            "force-stop",
            "--user",
            str(TEST_USER_ID),
            "com.android.settings",
        ],
        check=False,
    )
    print("Checking logcat for profcollectd errors/warnings...")
    logcat = self.run_adb(["logcat", "-d"]).stdout
    relevant_lines = []
    avc_lines = []
    for line in logcat.splitlines():
      if "profcollectd" in line:
        relevant_lines.append(line)
        if "avc: denied" in line or "avc:  denied" in line:
          avc_lines.append(line)
    if relevant_lines:
      print("--- Relevant Logcat Lines ---")
      for line in relevant_lines:
        print(line)
      print("-----------------------------")
    if ASSERT_NO_AVC and avc_lines:
      self.fail(
          "SELinux AVC denials detected for profcollectd:\n"
          + "\n".join(avc_lines)
      )
    if self.initial_user != str(TEST_USER_ID):
      print(f"Restoring user to {self.initial_user}...")
      self.run_adb(["shell", "am", "switch-user", self.initial_user])

  def run_adb(self, args, check=True, capture_output=True):
    cmd = self.adb_prefix + args
    try:
      result = subprocess.run(
          cmd,
          check=check,
          capture_output=capture_output,
          text=True,
          errors="replace",
      )
      return result
    except subprocess.CalledProcessError as e:
      print(f"Command {' '.join(cmd)} failed with exit code {e.returncode}")
      print(f"Stdout: {e.stdout}")
      print(f"Stderr: {e.stderr}")
      raise

  def sync_binaries(self):
    if NO_SYNC_BINARIES:
      print(
          "Skipping binary sync (--no-sync-binaries or NO_SYNC_BINARIES=1 is"
          " set)."
      )
      return

    if not self.product_out:
      print("Warning: ANDROID_PRODUCT_OUT is not set, skipping sync.")
      return

    print(f"ANDROID_PRODUCT_OUT is set to {self.product_out}")
    print("Attempting to sync profcollectd files...")
    remount_result = self.run_adb(["remount"], check=False)
    output = (remount_result.stdout + remount_result.stderr).lower()
    if "reboot" in output:
      print("adb remount requested a reboot. Rebooting device...")
      self.run_adb(["reboot"])
      self.run_adb(["wait-for-device"])
      time.sleep(5)
      self.run_adb(["root"])
      remount_result = self.run_adb(["remount"], check=False)

    if remount_result.returncode != 0:
      raise RuntimeError(
          f"adb remount failed with exit code {remount_result.returncode}:"
          f" {remount_result.stderr.strip()}"
      )

    binaries = [
        ("system/bin/profcollectd", "/system/bin/profcollectd"),
        ("system/bin/profcollectctl", "/system/bin/profcollectctl"),
        (
            "system/lib64/liblibprofcollectd.dylib.so",
            "/system/lib64/liblibprofcollectd.dylib.so",
        ),
        (
            "system/lib64/libsimpleperf_profcollect.so",
            "/system/lib64/libsimpleperf_profcollect.so",
        ),
        ("system/lib64/libsimpleperf.so", "/system/lib64/libsimpleperf.so"),
    ]
    for local, remote in binaries:
      self.run_adb(["push", str(Path(self.product_out) / local), remote])

  def find_files(self, directory, suffix):
    ls_result = self.run_adb(["shell", "ls", directory], check=False)
    if ls_result.returncode != 0:
      return []
    files = ls_result.stdout.strip().split()
    return [f for f in files if f.endswith(suffix)]

  def trace_and_verify(self, trace_args, tag):
    print(
        f"Testing trace with args {trace_args} and tag {tag} for user"
        f" {TEST_USER_ID}..."
    )
    self.run_adb(
        ["shell", "profcollectctl"] + trace_args + ["--user", str(TEST_USER_ID)]
    )
    self.verify_trace_file(tag)

  def test_trace_system(self):
    with self.system_workload():
      self.trace_and_verify(
          ["trace", "-t", "system_trace", "-d", "2000"], "system_trace"
      )

  def test_trace_app(self):
    # Use Settings app for tracing as it is profileable and easier to trigger activity
    with self.app_workload(
        "com.android.settings", ["-a", "android.settings.SETTINGS"]
    ):
      self.trace_and_verify(
          [
              "trace-app",
              "com.android.settings",
              "-t",
              "app_trace",
              "-d",
              "2000",
          ],
          "app_trace",
      )

  def verify_trace_file(self, tag):
    # 1. Verify trace file exists
    trace_files = self.find_files(TRACE_DIR, f"_{tag}.etmtrace")
    self.assertTrue(
        trace_files, f"No trace file found for tag {tag} in {TRACE_DIR}"
    )
    trace_file = trace_files[0]
    print(f"Found trace file: {trace_file}")

    # 2. Convert trace to profile
    print("Processing trace...")
    self.run_adb(
        ["shell", "profcollectctl", "process", "--user", str(TEST_USER_ID)]
    )

    # 3. Verify trace file is gone
    trace_files_after = self.find_files(TRACE_DIR, f"_{tag}.etmtrace")
    self.assertNotIn(
        trace_file,
        trace_files_after,
        "Trace file was not deleted after processing",
    )

    # 4. Verify profile file exists
    expected_profile = trace_file.replace(".etmtrace", ".data")
    profile_files = self.find_files(PROFILE_DIR, expected_profile)
    self.assertTrue(
        profile_files,
        f"Expected profile file {expected_profile} not found in {PROFILE_DIR}",
    )
    profile_file_path = f"{PROFILE_DIR}/{expected_profile}"

    # 5. Verify profile content
    self.verify_profile_content(profile_file_path)
    print(f"Verified trace file and profile content for tag {tag}")

  def verify_profile_content(self, profile_file_path):
    print(f"Dumping profile {profile_file_path}...")
    dump_res = self.run_adb(
        ["shell", "simpleperf", "inject", "--dump", profile_file_path]
    )
    dump_output = dump_res.stdout

    if DUMP_PROFILE:
      print(f"--- Profile Dump ({profile_file_path}) ---")
      print(dump_output)
      print("------------------------------------------")

    self.assertTrue(dump_output.strip(), "Profile dump is empty")

    # Check for valid branch data indicators (e.g., "dso", "bin", "lib", "kernel")
    has_valid_data = any(
        x in dump_output for x in ["dso", "bin", "lib", "kernel"]
    )
    self.assertTrue(
        has_valid_data,
        "Profile dump does not seem to contain valid branch"
        f" data:\n{dump_output}",
    )

  def verify_report_files(self, report_filename, expected_files):
    with tempfile.TemporaryDirectory() as tmpdir:
      local_path = os.path.join(tmpdir, "report.zip")
      self.run_adb(
          ["pull", f"{self.report_dir}/{report_filename}.zip", local_path]
      )

      with zipfile.ZipFile(local_path, "r") as zip_ref:
        namelist = zip_ref.namelist()
        print(f"Outer report zip content: {namelist}")

        # Check if it is a merged report (contains nested zip files)
        nested_zips = [name for name in namelist if name.endswith(".zip")]

        if nested_zips:
          print(f"Found nested zips: {nested_zips}")
          all_files = []
          for nested_zip_name in nested_zips:
            zip_ref.extract(nested_zip_name, tmpdir)
            nested_zip_path = os.path.join(tmpdir, nested_zip_name)
            with zipfile.ZipFile(nested_zip_path, "r") as nested_zip_ref:
              all_files.extend(nested_zip_ref.namelist())
        else:
          all_files = namelist

        print(f"All files in report: {all_files}")
        for expected in expected_files:
          self.assertTrue(
              any(expected in name for name in all_files),
              f"Expected {expected} not found in report: {all_files}",
          )

  def test_process_and_report(self):
    # 1. Record two system-wide trace files
    print("Recording first trace...")
    with self.system_workload():
      self.run_adb([
          "shell",
          "profcollectctl",
          "trace",
          "--user",
          str(TEST_USER_ID),
          "-t",
          "test_report_1",
          "-d",
          "2000",
      ])
    # Wait to ensure distinct timestamps and ETM device cooldown
    time.sleep(2)
    print("Recording second trace...")
    with self.system_workload():
      self.run_adb([
          "shell",
          "profcollectctl",
          "trace",
          "--user",
          str(TEST_USER_ID),
          "-t",
          "test_report_2",
          "-d",
          "2000",
      ])

    # Verify they exist
    trace_files = self.find_files(TRACE_DIR, ".etmtrace")
    self.assertEqual(
        len(trace_files),
        2,
        f"Expected 2 trace files, found {len(trace_files)}",
    )

    # 2. Process them
    print("Processing traces...")
    self.run_adb(
        ["shell", "profcollectctl", "process", "--user", str(TEST_USER_ID)]
    )

    # Verify traces are gone, and profiles exist
    trace_files_after = self.find_files(TRACE_DIR, ".etmtrace")
    self.assertEqual(
        len(trace_files_after),
        0,
        "Trace files were not deleted after processing",
    )
    profile_files = self.find_files(PROFILE_DIR, ".data")
    self.assertEqual(
        len(profile_files),
        2,
        f"Expected 2 profile files, found {len(profile_files)}",
    )

    # 3. Generate report
    print("Generating report...")
    report_res = self.run_adb(
        ["shell", "profcollectctl", "report", "--user", str(TEST_USER_ID)]
    )
    match = re.search(r"Report created at: ([\w-]+)", report_res.stdout)
    self.assertIsNotNone(match, "Failed to parse report filename from stdout")
    report_filename = match.group(1)
    print(f"Generated report: {report_filename}")

    # 4. Check report file
    report_files = self.find_files(self.report_dir, f"{report_filename}.zip")
    self.assertTrue(
        report_files,
        f"Report file {report_filename}.zip not found in {self.report_dir}",
    )

    # Verify report zip content
    self.verify_report_files(
        report_filename,
        ["test_report_1.data", "test_report_2.data", "config.json", "trace.log"],
    )

  def get_expired_report_filename(self):
    # 15 days ago in 100-ns intervals since 1582
    intervals = int((time.time() - 15 * 24 * 3600 + 12219292800) * 10000000)
    time_low = intervals & 0xFFFFFFFF
    time_mid = (intervals >> 32) & 0xFFFF
    time_hi = (intervals >> 48) & 0x0FFF
    time_hi_and_version = time_hi | 0x1000
    u = uuid.UUID(
        fields=(
            time_low,
            time_mid,
            time_hi_and_version,
            0x80,
            0x00,
            0x123456789ABC,
        )
    )
    return str(u)

  def test_remove_old_report(self):
    expired_ts = (
        datetime.datetime.now() - datetime.timedelta(days=15)
    ).strftime("%Y-%m-%dT%H:%M:%S")

    # Create a very old report file
    print("Creating a fake old report...")
    old_report_filename = self.get_expired_report_filename()
    self.run_adb([
        "shell",
        "touch",
        "-d",
        expired_ts,
        f"{self.report_dir}/{old_report_filename}.zip",
    ])
    # Verify it exists
    old_reports = self.find_files(self.report_dir, f"{old_report_filename}.zip")
    self.assertTrue(old_reports, "Failed to create fake old report")

    # Create a fake expired profile right inside profile dir
    print("Creating a fake expired profile...")
    self.run_adb([
        "shell",
        "touch",
        "-d",
        expired_ts,
        f"{PROFILE_DIR}/fake.data",
    ])
    fake_profiles = self.find_files(PROFILE_DIR, "fake.data")
    self.assertTrue(fake_profiles, "Failed to create fake profile")

    # Create a fake expired raw trace right inside trace dir
    print("Creating a fake expired raw trace...")
    self.run_adb([
        "shell",
        "touch",
        "-d",
        expired_ts,
        f"{TRACE_DIR}/fake_old.etmtrace",
    ])
    fake_traces = self.find_files(TRACE_DIR, "fake_old.etmtrace")
    self.assertTrue(fake_traces, "Failed to create fake expired raw trace")

    # Create a fresh profile right now so that pack_report succeeds when generating report
    print("Creating a current fresh profile...")
    self.run_adb([
        "shell",
        "touch",
        f"{PROFILE_DIR}/current.data",
    ])
    current_profiles = self.find_files(PROFILE_DIR, "current.data")
    self.assertTrue(current_profiles, "Failed to create current fresh profile")

    # Generate report (which invokes process and triggers cleanup_old_user_data)
    print("Generating report...")
    report_res = self.run_adb(
        ["shell", "profcollectctl", "report", "--user", str(TEST_USER_ID)]
    )
    match = re.search(r"Report created at: ([\w-]+)", report_res.stdout)
    self.assertIsNotNone(match, "Failed to parse report filename from stdout")
    report_filename = match.group(1)
    print(f"Generated report: {report_filename}")

    # Verify old report is deleted right by cleanup
    old_reports_after = self.find_files(
        self.report_dir, f"{old_report_filename}.zip"
    )
    self.assertFalse(old_reports_after, "Old report was not deleted")

    # Verify expired profile is deleted right by cleanup
    fake_profiles_after = self.find_files(PROFILE_DIR, "fake.data")
    self.assertFalse(fake_profiles_after, "Expired profile was not deleted")

    # Verify expired raw trace is deleted right by cleanup
    fake_traces_after = self.find_files(TRACE_DIR, "fake_old.etmtrace")
    self.assertFalse(fake_traces_after, "Expired raw trace was not deleted")

    # Verify new report exists right in report dir
    report_files = self.find_files(self.report_dir, f"{report_filename}.zip")
    self.assertTrue(
        report_files,
        f"Report file {report_filename}.zip not found in {self.report_dir}",
    )


if __name__ == "__main__":
  if "--dump-profile" in sys.argv:
    DUMP_PROFILE = True
    sys.argv.remove("--dump-profile")
  if "--assert-no-avc" in sys.argv:
    ASSERT_NO_AVC = True
    sys.argv.remove("--assert-no-avc")
  if "--no-sync-binaries" in sys.argv:
    NO_SYNC_BINARIES = True
    sys.argv.remove("--no-sync-binaries")
  unittest.main(verbosity=2)
