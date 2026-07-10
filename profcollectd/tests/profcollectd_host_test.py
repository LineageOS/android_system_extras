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

import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

DUMP_PROFILE = os.environ.get("DUMP_PROFILE") == "1"
ASSERT_NO_AVC = os.environ.get("ASSERT_NO_AVC") == "1"
NO_SYNC_BINARIES = os.environ.get("NO_SYNC_BINARIES") == "1"


class ProfcollectdHostTest(unittest.TestCase):

  def setUp(self):
    self.serial = os.environ.get("ANDROID_SERIAL")
    self.assertIsNotNone(self.serial, "ANDROID_SERIAL env var is not set")
    self.adb_prefix = ["adb", "-s", self.serial]
    self.product_out = os.environ.get("ANDROID_PRODUCT_OUT")

    # Run adb root first
    print("Running adb root...")
    self.run_adb(["root"])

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

    # Clear old traces and profiles
    print("Clearing old data...")
    self.run_adb(["shell", "rm", "-rf", "/data/misc/profcollectd/trace/*"])
    self.run_adb(["shell", "rm", "-f", "/data/misc/profcollectd/output/*.data"])

  def tearDown(self):
    self.stop_workload()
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

  def run_adb(self, args, check=True, capture_output=True):
    cmd = self.adb_prefix + args
    try:
      result = subprocess.run(
          cmd, check=check, capture_output=capture_output, text=True
      )
      return result
    except subprocess.CalledProcessError as e:
      print(f"Command {' '.join(cmd)} failed with exit code {e.returncode}")
      print(f"Stdout: {e.stdout}")
      print(f"Stderr: {e.stderr}")
      raise

  def sync_binaries(self):
    if NO_SYNC_BINARIES:
      print("Skipping binary sync (--no-sync-binaries or NO_SYNC_BINARIES=1 is set).")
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
          f"adb remount failed with exit code {remount_result.returncode}: {remount_result.stderr.strip()}"
      )

    binaries = [
        ("system/bin/profcollectd", "/system/bin/profcollectd"),
        ("system/bin/profcollectctl", "/system/bin/profcollectctl"),
        ("system/lib64/liblibprofcollectd.dylib.so", "/system/lib64/liblibprofcollectd.dylib.so"),
        ("system/lib64/libsimpleperf_profcollect.so", "/system/lib64/libsimpleperf_profcollect.so"),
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
    print(f"Testing trace with args {trace_args} and tag {tag}...")
    self.run_adb(["shell", "profcollectctl"] + trace_args)
    self.verify_trace_file(tag)

  def wakeup_and_generate_workload(self):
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
        "( for i in $(seq 10); do cmd statusbar expand-notifications; sleep 0.2; cmd statusbar collapse; sleep 0.2; done ) >/dev/null 2>&1 &",
    ])

  def stop_workload(self):
    self.run_adb(["shell", "pkill", "-f", "cmd statusbar"], check=False)
    self.run_adb(["shell", "cmd", "statusbar", "collapse"], check=False)

  def test_trace_system(self):
    self.wakeup_and_generate_workload()
    try:
      self.trace_and_verify(
          ["trace", "-t", "system_trace", "-d", "2000"], "system_trace"
      )
    finally:
      self.stop_workload()

  def test_trace_app(self):
    # com.android.systemui is always running
    self.wakeup_and_generate_workload()
    try:
      self.trace_and_verify(
          ["trace-app", "com.android.systemui", "-t", "app_trace", "-d", "2000"],
          "app_trace",
      )
    finally:
      self.stop_workload()

  def verify_trace_file(self, tag):
    # 1. Verify trace file exists
    trace_files = self.find_files("/data/misc/profcollectd/trace", f"_{tag}.etmtrace")
    self.assertTrue(trace_files, f"No trace file found for tag {tag}")
    trace_file = trace_files[0]
    print(f"Found trace file: {trace_file}")

    # 2. Convert trace to profile
    print("Processing trace...")
    self.run_adb(["shell", "profcollectctl", "process"])

    # 3. Verify trace file is gone
    trace_files_after = self.find_files("/data/misc/profcollectd/trace", f"_{tag}.etmtrace")
    self.assertNotIn(trace_file, trace_files_after, "Trace file was not deleted after processing")

    # 4. Verify profile file exists
    expected_profile = trace_file.replace(".etmtrace", ".data")
    profile_files = self.find_files("/data/misc/profcollectd/output", expected_profile)
    self.assertTrue(profile_files, f"Expected profile file {expected_profile} not found")
    profile_file_path = str(Path("/data/misc/profcollectd/output") / expected_profile)

    # 5. Verify profile content
    self.verify_profile_content(profile_file_path)
    print(f"Verified trace file and profile content for tag {tag}")

  def verify_profile_content(self, profile_file_path):
    print(f"Dumping profile {profile_file_path}...")
    dump_res = self.run_adb(["shell", "simpleperf", "inject", "--dump", profile_file_path])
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
        f"Profile dump does not seem to contain valid branch data:\n{dump_output}"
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
