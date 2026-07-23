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
import shlex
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
APP_TRACE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/app_trace"
APP_PROFILE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/app_output"


class DeviceHelper:
  """Helper class to manage device operations and daemon lifecycle."""

  def __init__(self, user_id: int):
    self.user_id = user_id
    self.serial = os.environ.get("ANDROID_SERIAL")
    if not self.serial:
      raise RuntimeError("ANDROID_SERIAL env var is not set")
    self.adb_prefix = ["adb", "-s", self.serial]
    self.product_out = os.environ.get("ANDROID_PRODUCT_OUT")
    self._synced_binaries = False
    self.initial_user = None
    self.report_dir = None

  def run_adb(self, args, check=True, capture_output=True):
    cmd = self.adb_prefix + args
    try:
      return subprocess.run(
          cmd,
          check=check,
          capture_output=capture_output,
          text=True,
          errors="replace",
      )
    except subprocess.CalledProcessError as e:
      print(f"Command {' '.join(cmd)} failed with exit code {e.returncode}")
      print(f"Stdout: {e.stdout}")
      print(f"Stderr: {e.stderr}")
      raise

  def ensure_adb_root(self):
    print("Running adb root...")
    self.run_adb(["root"])

  def switch_to_test_user(self):
    self.initial_user = self.run_adb(
        ["shell", "am", "get-current-user"]
    ).stdout.strip()
    if self.initial_user != str(self.user_id):
      print(f"Switching user to {self.user_id}...")
      self.run_adb(["shell", "am", "switch-user", str(self.user_id)])
      time.sleep(5)

  def restore_initial_user(self):
    if self.initial_user and self.initial_user != str(self.user_id):
      print(f"Restoring user to {self.initial_user}...")
      self.run_adb(["shell", "am", "switch-user", self.initial_user])

  def wake_and_unlock(self):
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    self.run_adb(["shell", "wm", "dismiss-keyguard"])

  def clear_logcat(self):
    self.run_adb(["logcat", "-c"])

  def verify_daemon_running(self):
    ps_result = self.run_adb(["shell", "ps", "-A"])
    if "profcollectd" not in ps_result.stdout:
      raise RuntimeError("profcollectd process not found")

  def initialize_report_dir(self):
    is_debuggable_res = self.run_adb(["shell", "getprop", "ro.debuggable"])
    is_debuggable = is_debuggable_res.stdout.strip() == "1"
    self.report_dir = (
        "/data/misc/profcollectd/report" if is_debuggable else REPORT_DIR
    )

  def check_logcat_avc(self):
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
      raise RuntimeError(
          "SELinux AVC denials detected for profcollectd:\n"
          + "\n".join(avc_lines)
      )

  def restart_daemon(self):
    print("Restarting profcollectd...")
    self.run_adb(["shell", "stop", "profcollectd"], check=False)
    if not self._synced_binaries:
      self.sync_binaries()
      self._synced_binaries = True
    self.run_adb(["shell", "start", "profcollectd"])
    time.sleep(2)

  def sync_binaries(self):
    if NO_SYNC_BINARIES:
      print("Skipping binary sync.")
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

  def create_file(self, path, date_str=None, content=None):
    quoted_path = shlex.quote(path)
    if content is not None:
      cmd = f"printf -- %s {shlex.quote(content)} > {quoted_path}"
      self.run_adb(["shell", cmd])
    else:
      cmd = ["shell", "touch"]
      if date_str:
        cmd.extend(["-d", date_str])
      cmd.append(quoted_path)
      self.run_adb(cmd)
    if content is not None and date_str:
      self.run_adb(["shell", "touch", "-d", date_str, quoted_path])

  def delete_files(self, path):
    if "*" in path:
      dir_part, glob_part = path.rsplit("/", 1)
      shell_cmd = f"rm -rf {shlex.quote(dir_part)}/{glob_part}"
    else:
      shell_cmd = f"rm -rf {shlex.quote(path)}"
    self.run_adb(["shell", shell_cmd], check=False)

  def find_files(self, directory, suffix):
    ls_result = self.run_adb(
        ["shell", "ls", shlex.quote(directory)], check=False
    )
    if ls_result.returncode != 0:
      return []
    files = ls_result.stdout.strip().split()
    return [f for f in files if f.endswith(suffix)]

  def clear_data(self):
    print(f"Clearing old data for user {self.user_id}...")
    report_target = self.report_dir or REPORT_DIR
    for path in [
        f"{TRACE_DIR}/*",
        f"{PROFILE_DIR}/*.data",
        f"{APP_TRACE_DIR}/*",
        f"{APP_PROFILE_DIR}/*.data",
        f"{report_target}/*.zip",
    ]:
      self.delete_files(path)

  def profcollectctl(self, args, check=True):
    return self.run_adb(
        ["shell", "profcollectctl"] + list(args) + ["--user", str(self.user_id)],
        check=check,
    )

  def trace_system(self, tag, duration_ms=2000, check=True):
    return self.profcollectctl(
        ["trace", "-t", tag, "-d", str(duration_ms)], check=check
    )

  def trace_app(self, package_name, tag, duration_ms=2000, check=True):
    return self.profcollectctl(
        ["trace-app", package_name, "-t", tag, "-d", str(duration_ms)],
        check=check,
    )

  def process(self):
    return self.profcollectctl(["process"])

  def generate_report(self):
    print("Generating report...")
    report_res = self.profcollectctl(["report"])
    match = re.search(r"Report created at: ([\w-]+)", report_res.stdout)
    if not match:
      raise RuntimeError(
          f"Failed to parse report filename from stdout: {report_res.stdout}"
      )
    report_filename = match.group(1)
    print(f"Generated report: {report_filename}")
    return report_filename

  def set_space_limit(self, limit_mb):
    self.run_adb([
        "shell",
        "device_config",
        "put",
        "profcollect_native_boot",
        "max_trace_limit_mb",
        str(limit_mb),
    ])
    self.restart_daemon()

  def clear_space_limit(self):
    self.run_adb([
        "shell",
        "device_config",
        "delete",
        "profcollect_native_boot",
        "max_trace_limit_mb",
    ])
    self.restart_daemon()


class WorkloadHelper:
  """Context managers for generating background workload during traces."""

  def __init__(self, device: DeviceHelper):
    self.device = device

  @contextmanager
  def system_workload(self):
    print("Waking up screen and generating background UI workload...")
    self.device.wake_and_unlock()
    self.device.run_adb(["shell", "input", "keyevent", "KEYCODE_HOME"])
    self.device.run_adb(["shell", "cmd", "statusbar", "expand-notifications"])
    time.sleep(0.2)
    self.device.run_adb(["shell", "cmd", "statusbar", "collapse"])
    self.device.run_adb([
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
      self.device.run_adb(["shell", "pkill", "-f", "cmd statusbar"], check=False)
      self.device.run_adb(["shell", "cmd", "statusbar", "collapse"], check=False)

  @contextmanager
  def app_workload(self, package_name, start_args):
    print("Waking up screen...")
    self.device.wake_and_unlock()
    self.device.run_adb(["shell", "input", "keyevent", "KEYCODE_HOME"])

    print(f"Starting {package_name}...")
    self.device.run_adb(
        ["shell", "am", "start", "--user", str(self.device.user_id)] + start_args
    )
    time.sleep(1)

    self.device.run_adb([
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
      self.device.run_adb(
          [
              "shell",
              "am",
              "force-stop",
              "--user",
              str(self.device.user_id),
              package_name,
          ],
          check=False,
      )
      self.device.run_adb(["shell", "pkill", "-f", "input keyevent"], check=False)

  def stop_background_workloads(self):
    self.device.run_adb(["shell", "pkill", "-f", "cmd statusbar"], check=False)
    self.device.run_adb(["shell", "cmd", "statusbar", "collapse"], check=False)
    self.device.run_adb(["shell", "pkill", "-f", "input keyevent"], check=False)
    self.device.run_adb(
        [
            "shell",
            "am",
            "force-stop",
            "--user",
            str(self.device.user_id),
            "com.android.settings",
        ],
        check=False,
    )


class ProfileVerifier:
  """Verification helper for trace files, profiles, and report zip archives."""

  def __init__(self, device: DeviceHelper):
    self.device = device

  def assert_file_exists(self, directory, suffix, msg=None):
    files = self.device.find_files(directory, suffix)
    if not files:
      raise AssertionError(
          msg or f"File ending with {suffix} not found in {directory}"
      )
    return files[0]

  def assert_file_not_exists(self, directory, suffix, msg=None):
    files = self.device.find_files(directory, suffix)
    if files:
      raise AssertionError(
          msg
          or f"Unexpected file ending with {suffix} found in"
          f" {directory}: {files}"
      )

  def verify_trace_and_profile(
      self, tag, trace_dir=TRACE_DIR, profile_dir=PROFILE_DIR
  ):
    trace_file = self.assert_file_exists(
        trace_dir, f"_{tag}.etmtrace", f"No trace file found for tag {tag}"
    )
    print(f"Found trace file: {trace_file}")

    print("Processing trace...")
    self.device.process()

    self.assert_file_not_exists(
        trace_dir,
        trace_file,
        "Trace file was not deleted after processing",
    )

    expected_profile = trace_file.replace(".etmtrace", ".data")
    self.assert_file_exists(
        profile_dir,
        expected_profile,
        f"Expected profile {expected_profile} not found in {profile_dir}",
    )

    self.verify_profile_content(f"{profile_dir}/{expected_profile}")
    print(f"Verified trace file and profile content for tag {tag}")

  def verify_profile_content(self, profile_file_path):
    print(f"Dumping profile {profile_file_path}...")
    dump_res = self.device.run_adb(
        ["shell", "simpleperf", "inject", "--dump", profile_file_path]
    )
    dump_output = dump_res.stdout

    if DUMP_PROFILE:
      print(f"--- Profile Dump ({profile_file_path}) ---")
      print(dump_output)
      print("------------------------------------------")

    if not dump_output.strip():
      raise AssertionError(f"Profile dump is empty for {profile_file_path}")

    has_valid_data = any(
        x in dump_output for x in ["dso", "bin", "lib", "kernel"]
    )
    if not has_valid_data:
      raise AssertionError(
          f"Profile dump does not contain valid branch data:\n{dump_output}"
      )

  def verify_report_files(self, report_filename, expected_files):
    with tempfile.TemporaryDirectory() as tmpdir:
      local_path = os.path.join(tmpdir, "report.zip")
      self.device.run_adb(
          ["pull", f"{self.device.report_dir}/{report_filename}.zip", local_path]
      )

      with zipfile.ZipFile(local_path, "r") as zip_ref:
        namelist = zip_ref.namelist()
        nested_zips = [name for name in namelist if name.endswith(".zip")]

        if nested_zips:
          all_files = []
          for nested_zip_name in nested_zips:
            zip_ref.extract(nested_zip_name, tmpdir)
            nested_zip_path = os.path.join(tmpdir, nested_zip_name)
            with zipfile.ZipFile(nested_zip_path, "r") as nested_zip_ref:
              all_files.extend(nested_zip_ref.namelist())
        else:
          all_files = namelist

        for expected in expected_files:
          if not any(expected in name for name in all_files):
            raise AssertionError(
                f"Expected {expected} not found in report: {all_files}"
            )


class ProfcollectdHostTest(unittest.TestCase):
  """Host test suite verifying profcollectd trace collection, processing, and reporting."""

  def setUp(self):
    self.device = DeviceHelper(TEST_USER_ID)
    self.workload = WorkloadHelper(self.device)
    self.verifier = ProfileVerifier(self.device)

    self.device.ensure_adb_root()
    self.device.switch_to_test_user()
    self.device.wake_and_unlock()
    self.device.clear_logcat()
    self.device.restart_daemon()
    self.device.verify_daemon_running()
    self.device.initialize_report_dir()
    self.device.clear_data()

  def tearDown(self):
    self.workload.stop_background_workloads()
    self.device.check_logcat_avc()
    self.device.restore_initial_user()

  def get_expired_report_filename(self):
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

  def test_trace_system(self):
    with self.workload.system_workload():
      self.device.trace_system("system_trace", duration_ms=2000)
      self.verifier.verify_trace_and_profile("system_trace")

  def test_trace_app(self):
    with self.workload.app_workload(
        "com.android.settings", ["-a", "android.settings.SETTINGS"]
    ):
      self.device.trace_app(
          "com.android.settings", "app_trace", duration_ms=2000
      )
      self.verifier.verify_trace_and_profile(
          "app_trace", trace_dir=APP_TRACE_DIR, profile_dir=APP_PROFILE_DIR
      )

  def test_process_and_report(self):
    print("Recording first trace...")
    with self.workload.system_workload():
      self.device.trace_system("test_report_1", duration_ms=2000)
    time.sleep(2)

    print("Recording second trace...")
    with self.workload.system_workload():
      self.device.trace_system("test_report_2", duration_ms=2000)

    self.assertEqual(
        len(self.device.find_files(TRACE_DIR, ".etmtrace")), 2
    )

    print("Processing traces...")
    self.device.process()

    self.assertEqual(
        len(self.device.find_files(TRACE_DIR, ".etmtrace")), 0
    )
    self.assertEqual(
        len(self.device.find_files(PROFILE_DIR, ".data")), 2
    )

    report_filename = self.device.generate_report()

    self.verifier.assert_file_exists(
        self.device.report_dir, f"{report_filename}.zip"
    )
    self.verifier.verify_report_files(
        report_filename,
        ["test_report_1.data", "test_report_2.data", "config.json", "trace.log"],
    )

  def test_remove_old_report(self):
    expired_ts = (
        datetime.datetime.now() - datetime.timedelta(days=15)
    ).strftime("%Y-%m-%dT%H:%M:%S")

    old_report_filename = self.get_expired_report_filename()
    self.device.create_file(
        f"{self.device.report_dir}/{old_report_filename}.zip", expired_ts
    )
    self.device.create_file(f"{PROFILE_DIR}/fake.data", expired_ts)
    self.device.create_file(f"{TRACE_DIR}/fake_old.etmtrace", expired_ts)
    self.device.create_file(f"{APP_PROFILE_DIR}/fake_app.data", expired_ts)
    self.device.create_file(f"{APP_TRACE_DIR}/fake_app_old.etmtrace", expired_ts)

    self.device.create_file(f"{PROFILE_DIR}/current.data")

    report_filename = self.device.generate_report()

    self.verifier.assert_file_not_exists(
        self.device.report_dir, f"{old_report_filename}.zip"
    )
    self.verifier.assert_file_not_exists(PROFILE_DIR, "fake.data")
    self.verifier.assert_file_not_exists(TRACE_DIR, "fake_old.etmtrace")
    self.verifier.assert_file_not_exists(APP_PROFILE_DIR, "fake_app.data")
    self.verifier.assert_file_not_exists(APP_TRACE_DIR, "fake_app_old.etmtrace")

    self.verifier.assert_file_exists(
        self.device.report_dir, f"{report_filename}.zip"
    )

  def test_space_limit(self):
    print("Testing space limit check across trace directories...")
    self.device.set_space_limit(0)

    try:
      self.device.create_file(
          f"{APP_TRACE_DIR}/existing_app_trace.etmtrace",
          content="dummy_data",
      )

      self.device.trace_system(
          "blocked_system_trace", duration_ms=1000, check=False
      )
      self.verifier.assert_file_not_exists(
          TRACE_DIR, "_blocked_system_trace.etmtrace"
      )

      self.device.trace_app(
          "com.android.settings",
          "blocked_app_trace",
          duration_ms=1000,
          check=False,
      )
      self.verifier.assert_file_not_exists(
          APP_TRACE_DIR, "_blocked_app_trace.etmtrace"
      )
    finally:
      self.device.delete_files(f"{APP_TRACE_DIR}/existing_app_trace.etmtrace")
      self.device.clear_space_limit()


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
