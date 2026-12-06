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
from typing import Iterator, Sequence
import unittest
import uuid
import zipfile

DUMP_PROFILE = os.environ.get("DUMP_PROFILE") == "1"
ASSERT_NO_AVC = os.environ.get("ASSERT_NO_AVC") == "1"
# Skip binary syncing when running in automated presubmit/postsubmit CI environments
# (atest sets LOCAL_MODE=1 for local testing).
NO_SYNC_BINARIES = (
    os.environ.get("NO_SYNC_BINARIES") == "1"
    or os.environ.get("LOCAL_MODE") != "1"
)
TEST_USER_ID = int(os.environ.get("TEST_USER_ID", "0"))

TRACE_EXTENSIONS = [".etmtrace", ".lbrtrace", ".loggingtrace"]

TRACE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/trace"
PROFILE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/output"
REPORT_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/report"
APP_TRACE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/app_trace"
APP_PROFILE_DIR = f"/data/misc_ce/{TEST_USER_ID}/profcollectd/app_output"


class DeviceHelper:
  """Helper class to manage device operations and daemon lifecycle."""

  def __init__(self, user_id: int) -> None:
    self.user_id = user_id
    self.product_out = os.environ.get("ANDROID_PRODUCT_OUT")
    self.initial_user: str | None = None
    self.report_dir: str | None = None
    self.using_logging_trace_provider: bool = False

  def ensure_adb_root(self) -> None:
    self.run_adb(["root"], check=False)
    self.run_adb(["wait-for-device"])

  def run_adb(
      self,
      args: Sequence[str],
      check: bool = True,
      capture_output: bool = True,
  ) -> subprocess.CompletedProcess[str]:
    cmd = ["adb"] + list(args)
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

  def switch_to_test_user(self) -> None:
    self.initial_user = self.run_adb(
        ["shell", "am", "get-current-user"]
    ).stdout.strip()
    if self.initial_user != str(self.user_id):
      print(f"Switching user to {self.user_id}...")
      self.run_adb(["shell", "am", "switch-user", str(self.user_id)])
      time.sleep(5)

  def restore_initial_user(self) -> None:
    if self.initial_user and self.initial_user != str(self.user_id):
      print(f"Restoring user to {self.initial_user}...")
      self.run_adb(["shell", "am", "switch-user", self.initial_user])

  def wake_and_unlock(self) -> None:
    self.run_adb(["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    self.run_adb(["shell", "wm", "dismiss-keyguard"])

  def clear_logcat(self) -> None:
    self.run_adb(["logcat", "-c"])

  def verify_daemon_running(self) -> None:
    ps_result = self.run_adb(["shell", "ps", "-A"])
    if "profcollectd" not in ps_result.stdout:
      raise RuntimeError("profcollectd process not found")

  def initialize_report_dir(self) -> None:
    is_debuggable_res = self.run_adb(["shell", "getprop", "ro.debuggable"])
    is_debuggable = is_debuggable_res.stdout.strip() == "1"
    self.report_dir = (
        "/data/misc/profcollectd/report" if is_debuggable else REPORT_DIR
    )

  def check_logcat_avc(self) -> None:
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

  def restart_daemon(self) -> None:
    print("Restarting profcollectd...")
    self.run_adb(["shell", "stop", "profcollectd"], check=False)
    self.run_adb(["shell", "start", "profcollectd"])
    time.sleep(2)

  def sync_binaries(self) -> None:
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

    for binary in ('profcollectd', 'profcollectctl', 'simpleperf'):
      self.run_adb(["push", f"{self.product_out}/system/bin/{binary}", "/system/bin"])
    self.run_adb(["push", f"{self.product_out}/system/lib64", "/system"])

  def get_test_app_path(self, app_name: str = "ProfcollectdTestApp") -> Path:
    # 1. Local workstation build tree (via atest / lunch)
    if self.product_out:
      out_path = (
          Path(self.product_out)
          / f"data/app/{app_name}/{app_name}.apk"
      )
      if out_path.exists():
        return out_path
      test_app_candidates = list(
          Path(self.product_out).glob(
              f"testcases/{app_name}/**/{app_name}.apk"
          )
      )
      if not test_app_candidates:
        test_app_candidates = list(
            Path(self.product_out).glob(f"**/{app_name}.apk")
        )
      test_apps = [
          p
          for p in test_app_candidates
          if "symbols" not in p.parts and "intermediates" not in p.parts
      ]
      if test_apps:
        test_apps.sort(
            key=lambda p: (
                0 if "arm64" in p.parts or "x86_64" in p.parts else 1,
                str(p),
            )
        )
        return test_apps[0]

    # 2. Tradefed / ATP CI lab environment (relative to test binary)
    for parent in [
        Path(__file__).resolve().parent,
        Path(__file__).resolve().parent.parent,
    ]:
      apk_path = parent / f"{app_name}.apk"
      if apk_path.exists():
        print(f"Found {app_name}.apk at: {apk_path}")
        return apk_path

    candidate_paths = [
        p / f"{app_name}.apk"
        for p in [Path(__file__).resolve().parent, Path(__file__).resolve().parent.parent]
    ]
    raise RuntimeError(
        f"Could not locate {app_name}.apk. Searched in ANDROID_PRODUCT_OUT "
        f"and {candidate_paths}"
    )

  def install_test_apps(self) -> None:
    for app_name in ["ProfcollectdTestApp", "ProfcollectdUnprofileableApp"]:
      app_path = self.get_test_app_path(app_name)
      print(f"Installing {app_name} from {app_path}...")
      self.run_adb(["install", "-r", "-g", str(app_path)], check=True)

  def uninstall_test_apps(self) -> None:
    for pkg in [
        "com.android.profcollectd.testapp",
        "com.android.profcollectd.unprofileabletestapp",
    ]:
      print(f"Uninstalling {pkg}...")
      self.run_adb(["uninstall", pkg], check=False)

  def create_file(
      self,
      path: str,
      date_str: str | None = None,
      content: str | None = None,
  ) -> None:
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

  def delete_files(self, path: str) -> None:
    if "*" in path:
      dir_part, glob_part = path.rsplit("/", 1)
      shell_cmd = f"rm -rf {shlex.quote(dir_part)}/{glob_part}"
    else:
      shell_cmd = f"rm -rf {shlex.quote(path)}"
    self.run_adb(["shell", shell_cmd], check=False)

  def find_files(
      self, directory: str, suffix: str | Sequence[str]
  ) -> list[str]:
    ls_result = self.run_adb(
        ["shell", "ls", shlex.quote(directory)], check=False
    )
    if ls_result.returncode != 0:
      return []
    files = ls_result.stdout.strip().split()
    suffixes = tuple(suffix) if isinstance(suffix, (list, tuple)) else suffix
    return [f for f in files if f.endswith(suffixes)]

  def has_hardware_trace_support(self) -> bool:
    try:
      etm_cmd = [
          "shell",
          "simpleperf",
          "record",
          "-e",
          "cs-etm:u",
          "-o",
          "/data/local/tmp/perf.data",
          "sleep",
          "1",
      ]
      if self.run_adb(etm_cmd, check=False).returncode == 0:
        return True

      lbr_cmd = [
          "shell",
          "simpleperf",
          "record",
          "-e",
          "BR_INST_RETIRED.NEAR_TAKEN:u",
          "-b",
          "-o",
          "/data/local/tmp/perf.data",
          "sleep",
          "1",
      ]
      return self.run_adb(lbr_cmd, check=False).returncode == 0
    finally:
      self.delete_files("/data/local/tmp/perf.data")

  def enable_logging_trace_provider(self) -> None:
    self.run_adb([
        "shell",
        "setprop",
        "debug.profcollectd.enable_logging_trace_provider",
        "1",
    ])
    self.using_logging_trace_provider = True

  def disable_logging_trace_provider(self) -> None:
    self.run_adb([
        "shell",
        "setprop",
        "debug.profcollectd.enable_logging_trace_provider",
        '""',
    ])
    self.using_logging_trace_provider = False

  def set_test_non_debuggable(self, enabled: bool | None) -> None:
    val = '""' if enabled is None else ("1" if enabled else "0")
    self.run_adb([
        "shell",
        "setprop",
        "debug.profcollectd.test_non_debuggable",
        val,
    ])

  def clear_data(self) -> None:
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

  def profcollectctl(
      self, args: Sequence[str], check: bool = True
  ) -> subprocess.CompletedProcess[str]:
    return self.run_adb(
        ["shell", "profcollectctl"] + list(args) + ["--user", str(self.user_id)],
        check=check,
    )

  def trace_system(
      self, tag: str, duration_ms: int = 2000, check: bool = True
  ) -> subprocess.CompletedProcess[str]:
    return self.profcollectctl(
        ["trace", "-t", tag, "-d", str(duration_ms)], check=check
    )

  def trace_app(
      self,
      package_name: str,
      tag: str,
      duration_ms: int = 2000,
      check: bool = True,
  ) -> subprocess.CompletedProcess[str]:
    return self.profcollectctl(
        ["trace-app", package_name, "-t", tag, "-d", str(duration_ms)],
        check=check,
    )

  def process(self) -> subprocess.CompletedProcess[str]:
    return self.profcollectctl(["process"])

  def generate_report(self) -> str:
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

  def set_space_limit(self, limit_mb: int) -> None:
    self.run_adb([
        "shell",
        "device_config",
        "put",
        "profcollect_native_boot",
        "max_trace_limit_mb",
        str(limit_mb),
    ])
    self.restart_daemon()

  def clear_space_limit(self) -> None:
    self.run_adb([
        "shell",
        "device_config",
        "put",
        "profcollect_native_boot",
        "max_trace_limit_mb",
        "768",
    ])
    self.restart_daemon()


class WorkloadHelper:
  """Context managers for generating background workload during traces."""

  def __init__(self, device: DeviceHelper) -> None:
    self.device = device

  @contextmanager
  def system_workload(self) -> Iterator[None]:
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
  def app_workload(
      self, package_name: str, start_args: Sequence[str]
  ) -> Iterator[None]:
    print("Waking up screen...")
    self.device.wake_and_unlock()
    self.device.run_adb(["shell", "input", "keyevent", "KEYCODE_HOME"])

    print(f"Starting {package_name}...")
    self.device.run_adb(
        ["shell", "am", "start", "--user", str(self.device.user_id)] + list(start_args)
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

  def stop_background_workloads(self) -> None:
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

  def __init__(self, device: DeviceHelper) -> None:
    self.device = device

  def assert_file_exists(
      self,
      directory: str,
      suffix: str | Sequence[str],
      msg: str | None = None,
  ) -> str:
    files = self.device.find_files(directory, suffix)
    if not files:
      raise AssertionError(
          msg or f"File ending with {suffix} not found in {directory}"
      )
    return files[0]

  def assert_file_not_exists(
      self,
      directory: str,
      suffix: str | Sequence[str],
      msg: str | None = None,
  ) -> None:
    files = self.device.find_files(directory, suffix)
    if files:
      raise AssertionError(
          msg
          or f"Unexpected file ending with {suffix} found in"
          f" {directory}: {files}"
      )

  def verify_trace_and_profile(
      self,
      tag: str,
      trace_dir: str = TRACE_DIR,
      profile_dir: str = PROFILE_DIR,
  ) -> None:
    trace_file = self.assert_file_exists(
        trace_dir,
        [f"_{tag}{ext}" for ext in TRACE_EXTENSIONS],
        f"No trace file found for tag {tag}",
    )
    print(f"Found trace file: {trace_file}")

    print("Processing trace...")
    self.device.process()

    self.assert_file_not_exists(
        trace_dir,
        trace_file,
        "Trace file was not deleted after processing",
    )

    expected_profile = trace_file
    for ext in TRACE_EXTENSIONS:
      expected_profile = expected_profile.replace(ext, ".data")

    self.assert_file_exists(
        profile_dir,
        expected_profile,
        f"Expected profile {expected_profile} not found in {profile_dir}",
    )

    profile_path = f"{profile_dir}/{expected_profile}"
    self.verify_profile_content(profile_path)
    print(f"Verified trace file and profile content for tag {tag}")
    return profile_path

  def verify_profile_content(self, profile_file_path: str) -> None:
    if self.device.using_logging_trace_provider:
      print(
          "Logging trace provider in use: skipping detailed profile branch"
          " data verification."
      )
      return

    print(f"Dumping profile {profile_file_path}...")
    dump_res = self.device.run_adb(
        ["shell", "simpleperf", "dump", "-i", profile_file_path]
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

  def get_binary_info(self, profile_file_path: str) -> str:
    print(f"Dumping binary info for {profile_file_path}...")
    dump_res = self.device.run_adb(
        [
            "shell",
            "simpleperf",
            "dump",
            "-i",
            profile_file_path,
            "--dump-binary-info",
        ]
    )
    return dump_res.stdout

  def get_meta_info(self, file_path: str) -> str:
    print(f"Dumping meta info for {file_path}...")
    dump_res = self.device.run_adb(
        [
            "shell",
            "simpleperf",
            "dump",
            "-i",
            file_path,
            "--dump-feature",
            "meta_info",
        ]
    )
    return dump_res.stdout

  def verify_report_files(
      self, report_filename: str, expected_files: Sequence[str]
  ) -> None:
    with tempfile.TemporaryDirectory() as tmpdir:
      local_path = os.path.join(tmpdir, "report.zip")
      self.device.run_adb(
          ["pull", f"{self.device.report_dir}/{report_filename}.zip", local_path]
      )

      with zipfile.ZipFile(local_path, "r") as zip_ref:
        namelist = zip_ref.namelist()
        nested_zips = [name for name in namelist if name.endswith(".zip")]
        if nested_zips:
          raise AssertionError(
              f"Report contains nested ZIP files: {nested_zips}. Expected flat archive."
          )

        for expected in expected_files:
          if not any(expected in name for name in namelist):
            raise AssertionError(
                f"Expected {expected} not found in report: {namelist}"
            )


class ProfcollectdHostTest(unittest.TestCase):
  """Host test suite verifying profcollectd trace collection, processing, and reporting."""

  device: DeviceHelper

  @classmethod
  def setUpClass(cls) -> None:
    super().setUpClass()
    cls.device = DeviceHelper(TEST_USER_ID)
    cls.device.ensure_adb_root()
    cls.device.sync_binaries()
    cls.device.install_test_apps()
    cls.device.switch_to_test_user()
    cls.device.wake_and_unlock()
    if not cls.device.has_hardware_trace_support():
      print(
          "Hardware trace (ETM/LBR) not supported: enabling"
          " debug.profcollectd.enable_logging_trace_provider"
      )
      cls.device.enable_logging_trace_provider()
    else:
      print("Hardware trace supported: using native ETM/LBR trace provider.")

  @classmethod
  def tearDownClass(cls) -> None:
    cls.device.uninstall_test_apps()
    if cls.device.using_logging_trace_provider:
      cls.device.disable_logging_trace_provider()
    cls.device.restore_initial_user()
    super().tearDownClass()

  def setUp(self) -> None:
    self.workload = WorkloadHelper(self.device)
    self.verifier = ProfileVerifier(self.device)

    self.device.clear_logcat()
    self.device.restart_daemon()
    self.device.verify_daemon_running()
    self.device.initialize_report_dir()
    self.device.clear_data()

  def tearDown(self) -> None:
    self.workload.stop_background_workloads()
    self.device.set_test_non_debuggable(None)
    self.device.check_logcat_avc()

  def get_expired_report_filename(self) -> str:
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

  def test_trace_system(self) -> None:
    with self.workload.system_workload():
      self.device.trace_system("system_trace", duration_ms=5000)
      self.verifier.verify_trace_and_profile("system_trace")

  def test_trace_app(self) -> None:
    pkg_name = "com.android.profcollectd.testapp"
    with self.workload.app_workload(
        pkg_name, ["-n", f"{pkg_name}/.MainActivity"]
    ):
      self.device.trace_app(pkg_name, "app_trace", duration_ms=5000)
      if not self.device.using_logging_trace_provider:
        trace_file = self.verifier.assert_file_exists(
            APP_TRACE_DIR,
            [f"_app_trace{ext}" for ext in TRACE_EXTENSIONS],
        )
        meta_info = self.verifier.get_meta_info(f"{APP_TRACE_DIR}/{trace_file}")
        self.assertIn("app_uid_map", meta_info)
      profile_file = self.verifier.verify_trace_and_profile(
          "app_trace", trace_dir=APP_TRACE_DIR, profile_dir=APP_PROFILE_DIR
      )
      if not self.device.using_logging_trace_provider:
        binary_info = self.verifier.get_binary_info(profile_file)
        self.assertIn("com.android.profcollectd.testapp", binary_info)
        self.assertIn("app_version_code: 1000", binary_info)
        self.assertIn("libprofcollectd_test_jni.so", binary_info)

  def test_profileable_app_filtering(self) -> None:
    if self.device.using_logging_trace_provider:
      self.skipTest(
          "Hardware trace not available; skipping profileable app filtering"
          " test."
      )

    unprofileable_pkg = "com.android.profcollectd.unprofileabletestapp"
    profileable_pkg = "com.android.profcollectd.testapp"
    main_activity = "com.android.profcollectd.testapp.MainActivity"

    # 1. Verify trace-app rejects non-profileable apps
    trace_app_res = self.device.trace_app(
        unprofileable_pkg, "blocked_app_trace", duration_ms=1000, check=False
    )
    self.assertNotEqual(
        trace_app_res.returncode,
        0,
        "trace-app should fail for non-profileable apps",
    )

    # 2. Record system trace while running both profileable and unprofileable apps
    with self.workload.app_workload(
        profileable_pkg, ["-n", f"{profileable_pkg}/{main_activity}"]
    ), self.workload.app_workload(
        unprofileable_pkg, ["-n", f"{unprofileable_pkg}/{main_activity}"]
    ):
      self.device.trace_system("profileable_filtering_trace", duration_ms=5000)

    trace_file = self.verifier.assert_file_exists(
        TRACE_DIR,
        [f"_profileable_filtering_trace{ext}" for ext in TRACE_EXTENSIONS],
    )
    trace_path = f"{TRACE_DIR}/{trace_file}"

    # 3. Verify --record-app-uid recorded app_uid_map in trace meta info
    meta_info = self.verifier.get_meta_info(trace_path)
    self.assertIn("app_uid_map", meta_info)

    # 4. Save trace file to backup, and test processing for both debuggable and user builds
    backup_trace_path = f"/data/local/tmp/{trace_file}.bak"
    self.device.run_adb(["shell", "cp", trace_path, backup_trace_path])

    expected_profile = trace_file
    for ext in TRACE_EXTENSIONS:
      expected_profile = expected_profile.replace(ext, ".data")
    profile_path = f"{PROFILE_DIR}/{expected_profile}"

    try:
      for enable_filtering in (True, False):
        self.device.run_adb(["shell", "cp", backup_trace_path, trace_path])
        self.device.run_adb(["shell", "chmod", "666", trace_path])
        self.device.set_test_non_debuggable(True if enable_filtering else None)
        self.device.restart_daemon()
        self.device.process()

        # Verify trace file was consumed and profile was generated
        self.verifier.assert_file_not_exists(
            TRACE_DIR,
            trace_file,
            "Trace file was not deleted after processing",
        )
        self.verifier.assert_file_exists(
            PROFILE_DIR,
            expected_profile,
            f"Expected profile {expected_profile} not found in {PROFILE_DIR}",
        )
        binary_info = self.verifier.get_binary_info(profile_path)
        self.assertIn("libprofcollectd_test_jni.so", binary_info)
        self.assertIn("com.android.profcollectd.testapp", binary_info)
        if enable_filtering:
          self.assertNotIn(
              "com.android.profcollectd.unprofileabletestapp", binary_info
          )
        else:
          self.assertIn(
              "com.android.profcollectd.unprofileabletestapp", binary_info
          )
        self.device.delete_files(profile_path)
    finally:
      self.device.delete_files(backup_trace_path)
      self.device.set_test_non_debuggable(None)

  def test_process_and_report(self) -> None:
    print("Recording first trace...")
    with self.workload.system_workload():
      self.device.trace_system("test_report_1", duration_ms=5000)
    time.sleep(2)

    print("Recording second trace...")
    with self.workload.system_workload():
      self.device.trace_system("test_report_2", duration_ms=5000)

    self.assertEqual(
        len(self.device.find_files(TRACE_DIR, TRACE_EXTENSIONS)), 2
    )

    print("Processing traces...")
    self.device.process()

    self.assertEqual(
        len(self.device.find_files(TRACE_DIR, TRACE_EXTENSIONS)), 0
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

  def test_remove_old_report(self) -> None:
    expired_ts = (
        datetime.datetime.now() - datetime.timedelta(days=15)
    ).strftime("%Y-%m-%dT%H:%M:%S")

    old_report_filename = self.get_expired_report_filename()
    self.device.create_file(
        f"{self.device.report_dir}/{old_report_filename}.zip", expired_ts
    )
    self.device.create_file(f"{PROFILE_DIR}/fake.data", expired_ts)
    self.device.create_file(f"{APP_PROFILE_DIR}/fake_app.data", expired_ts)
    for ext in TRACE_EXTENSIONS:
      self.device.create_file(f"{TRACE_DIR}/fake_old{ext}", expired_ts)
      self.device.create_file(f"{APP_TRACE_DIR}/fake_app_old{ext}", expired_ts)

    self.device.create_file(f"{PROFILE_DIR}/current.data")

    report_filename = self.device.generate_report()

    self.verifier.assert_file_not_exists(
        self.device.report_dir, f"{old_report_filename}.zip"
    )
    self.verifier.assert_file_not_exists(PROFILE_DIR, "fake.data")
    self.verifier.assert_file_not_exists(APP_PROFILE_DIR, "fake_app.data")
    for ext in TRACE_EXTENSIONS:
      self.verifier.assert_file_not_exists(TRACE_DIR, f"fake_old{ext}")
      self.verifier.assert_file_not_exists(APP_TRACE_DIR, f"fake_app_old{ext}")

    self.verifier.assert_file_exists(
        self.device.report_dir, f"{report_filename}.zip"
    )

  def test_space_limit(self) -> None:
    print("Testing space limit check across trace directories...")
    self.device.set_space_limit(0)

    try:
      self.device.create_file(
          f"{APP_TRACE_DIR}/existing_app_trace.loggingtrace",
          content="dummy_data",
      )

      self.device.trace_system(
          "blocked_system_trace", duration_ms=1000, check=False
      )
      self.verifier.assert_file_not_exists(
          TRACE_DIR, [f"_blocked_system_trace{ext}" for ext in TRACE_EXTENSIONS]
      )

      self.device.trace_app(
          "com.android.settings",
          "blocked_app_trace",
          duration_ms=1000,
          check=False,
      )
      self.verifier.assert_file_not_exists(
          APP_TRACE_DIR, [f"_blocked_app_trace{ext}" for ext in TRACE_EXTENSIONS]
      )
    finally:
      self.device.delete_files(f"{APP_TRACE_DIR}/existing_app_trace.loggingtrace")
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
