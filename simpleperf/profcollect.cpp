/*
 * Copyright (C) 2020 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <fcntl.h>
#include <spawn.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>
#include <cmd.h>
#include <packagelistparser/packagelistparser.h>
#include <time.h>
#include <wakelock/wakelock.h>

#include <include/simpleperf_profcollect.hpp>

extern char** environ;

namespace {

static constexpr const char* kSimpleperfPath = "/system/bin/simpleperf";
static android::base::unique_fd g_log_fd;
static android::base::LogFunction g_saved_log_func;

static void FileLogger(android::base::LogId id, android::base::LogSeverity severity,
                       const char* tag, const char* file, unsigned int line, const char* message) {
  if (g_log_fd.ok()) {
    char severity_char = android::base::kSeverityChars[severity];
    struct tm now;
    time_t t = time(nullptr);
    localtime_r(&t, &now);
    char timestamp[32];
    strftime(timestamp, sizeof(timestamp), "%m-%d %H:%M:%S", &now);
    std::string s = android::base::StrCat(tag ? tag : "", " ", std::string_view(&severity_char, 1),
                                          " ", timestamp, " ", file ? file : "", ":",
                                          std::to_string(line), "] ", message ? message : "", "\n");
    android::base::WriteStringToFd(s, g_log_fd);
  }
  if (g_saved_log_func) {
    g_saved_log_func(id, severity, tag, file, line, message);
  }
}

struct ETMSinks {
  bool has_etr = false;
  std::set<int> trbe_cpus;
};

static const ETMSinks& GetETMSinks() {
  static const ETMSinks sinks = []() {
    ETMSinks sinks;
    std::error_code ec;
    std::filesystem::path sinks_path = "/sys/bus/event_source/devices/cs_etm/sinks";
    if (!std::filesystem::is_directory(sinks_path, ec)) {
      return sinks;
    }
    std::filesystem::directory_iterator iter(sinks_path, ec);
    std::filesystem::directory_iterator end;
    while (!ec && iter != end) {
      std::string name = iter->path().filename().string();
      // TRBE sinks are named like "trbe0", "trbe1" for each CPU.
      if (name.starts_with("trbe")) {
        int cpu;
        if (android::base::ParseInt(&name[4], &cpu)) {
          sinks.trbe_cpus.insert(cpu);
        }
        // ETR sinks are named like "tmc_etr0", "tmc_etr".
      } else if (name.find("etr") != std::string::npos) {
        sinks.has_etr = true;
      }
      iter.increment(ec);
    }
    return sinks;
  }();
  return sinks;
}

static std::string ToCpuString(const std::set<int>& cpus) {
  std::vector<std::string> cpu_strs;
  for (int cpu : cpus) {
    cpu_strs.push_back(std::to_string(cpu));
  }
  return android::base::Join(cpu_strs, ",");
}

static std::optional<android::wakelock::WakeLock> GetWakeLock(bool system_wide) {
  if (system_wide) {
    return android::wakelock::WakeLock::tryGet("profcollectd");
  }
  return std::nullopt;
}

static bool RunSimpleperf(const std::vector<const char*>& args, std::string* output = nullptr) {
  LOG(INFO) << "Run " << android::base::Join(args, " ");
  std::vector<const char*> argv = {kSimpleperfPath};
  argv.insert(argv.end(), args.begin(), args.end());
  argv.push_back(nullptr);

  int pipe_fd[2] = {-1, -1};
  if (output != nullptr && pipe2(pipe_fd, O_CLOEXEC) != 0) {
    PLOG(ERROR) << "pipe2 failed";
    return false;
  }

  posix_spawn_file_actions_t actions;
  int ret = posix_spawn_file_actions_init(&actions);
  if (ret != 0) {
    LOG(ERROR) << "posix_spawn_file_actions_init failed: " << strerror(ret);
    if (pipe_fd[0] != -1) {
      close(pipe_fd[0]);
      close(pipe_fd[1]);
    }
    return false;
  }

  if (output != nullptr) {
    posix_spawn_file_actions_adddup2(&actions, pipe_fd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
  } else if (g_log_fd.ok()) {
    posix_spawn_file_actions_adddup2(&actions, g_log_fd.get(), STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, g_log_fd.get(), STDERR_FILENO);
  }

  pid_t pid;
  ret = posix_spawn(&pid, kSimpleperfPath, &actions, nullptr, const_cast<char* const*>(argv.data()),
                    environ);
  posix_spawn_file_actions_destroy(&actions);

  if (pipe_fd[1] != -1) {
    close(pipe_fd[1]);
  }

  if (ret != 0) {
    LOG(ERROR) << "posix_spawn failed for simpleperf " << android::base::Join(args, " ") << ": "
               << strerror(ret);
    if (pipe_fd[0] != -1) {
      close(pipe_fd[0]);
    }
    return false;
  }

  if (output != nullptr) {
    if (!android::base::ReadFdToString(pipe_fd[0], output)) {
      LOG(ERROR) << "ReadFdToString failed for simpleperf " << android::base::Join(args, " ");
    }
    close(pipe_fd[0]);
  }

  int status;
  while (waitpid(pid, &status, 0) == -1) {
    if (errno != EINTR) {
      PLOG(ERROR) << "waitpid failed for pid " << pid;
      return false;
    }
  }

  bool success = WIFEXITED(status) && WEXITSTATUS(status) == 0;
  if (!success) {
    if (WIFEXITED(status)) {
      LOG(ERROR) << "simpleperf " << (args.empty() ? "" : args[0]) << " exited with status "
                 << WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
      LOG(ERROR) << "simpleperf " << (args.empty() ? "" : args[0]) << " killed by signal "
                 << WTERMSIG(status);
    }
  }
  LOG(INFO) << "Run simpleperf result " << success;
  return success;
}

static bool HasFeature(const std::string& feature_name) {
  std::string output;
  if (!RunSimpleperf({"list", "--show-features"}, &output)) {
    return false;
  }
  for (const auto& line : android::base::Split(output, "\n")) {
    if (android::base::Trim(line) == feature_name) {
      return true;
    }
  }
  return false;
}

struct AppInfoCallbackData {
  const char* target_package;
  ProfcollectAppInfo* out_info;
  bool found;
};

}  // namespace

bool IsETMAvailable(bool require_trbe) {
  const auto& etm_sinks = GetETMSinks();
  bool result = !etm_sinks.trbe_cpus.empty();
  if (!require_trbe && etm_sinks.has_etr) {
    result = true;
  }
  LOG(INFO) << "IsETMAvailable(require_trbe=" << require_trbe << ") result " << result
            << " (has_etr=" << etm_sinks.has_etr
            << ", trbe_cpus=" << ToCpuString(etm_sinks.trbe_cpus) << ")";
  return result;
}

bool IsETMReady() {
  return HasFeature("cs-etm");
}

bool IsLBRAvailable() {
  return HasFeature("branch-sampling");
}

bool RunRecordCmd(const char** args, int arg_count) {
  std::vector<const char*> cmd_args = {"record"};
  cmd_args.insert(cmd_args.end(), args, args + arg_count);
  std::string cpu_str;
  auto check_etm_event = [](const char* s) {
    return std::string_view(s).find("cs-etm") != std::string_view::npos;
  };
  auto check_cpu_arg = [](const char* s) { return strcmp(s, "--cpu") == 0; };
  if (std::find_if(cmd_args.begin(), cmd_args.end(), check_etm_event) != cmd_args.end() &&
      std::find_if(cmd_args.begin(), cmd_args.end(), check_cpu_arg) == cmd_args.end()) {
    const std::set<int>& cpus_having_trbe = GetETMSinks().trbe_cpus;
    if (!cpus_having_trbe.empty()) {
      cpu_str = ToCpuString(cpus_having_trbe);
      cmd_args.emplace_back("--cpu");
      cmd_args.emplace_back(cpu_str.c_str());
    }
  }

  auto check_system_wide = [](const char* s) { return strcmp(s, "-a") == 0; };
  bool system_wide_recording =
      std::find_if(cmd_args.begin(), cmd_args.end(), check_system_wide) != cmd_args.end();
  auto wakelock = GetWakeLock(system_wide_recording);
  if (system_wide_recording && !wakelock) {
    LOG(ERROR) << "Record failed: Failed to request wakelock.";
    return false;
  }
  return RunSimpleperf(cmd_args);
}

bool RunInjectCmd(const char** args, int arg_count) {
  std::vector<const char*> cmd_args = {"inject"};
  cmd_args.insert(cmd_args.end(), args, args + arg_count);
  return RunSimpleperf(cmd_args);
}

void SetLogFile(const char* filename) {
  if (filename != nullptr && filename[0] != '\0') {
    int fd = TEMP_FAILURE_RETRY(open(filename, O_APPEND | O_CREAT | O_WRONLY | O_CLOEXEC, 0600));
    if (fd == -1) {
      PLOG(ERROR) << "failed to open " << filename;
      return;
    }
    g_log_fd.reset(fd);
    if (!g_saved_log_func) {
      g_saved_log_func = android::base::SetLogger(FileLogger);
    }
  } else {
    ResetLogFile();
  }
}

void ResetLogFile() {
  g_log_fd.reset();
  if (g_saved_log_func) {
    android::base::SetLogger(std::move(g_saved_log_func));
    g_saved_log_func = nullptr;
  }
}

const char* RunDeviceConfigCmd(const char** args, int arg_count) {
  std::vector<std::string_view> argv(args, args + arg_count);
  static std::string cmd_output;
  int stdin_pipe[2];
  int stdout_pipe[2];
  if (pipe2(stdin_pipe, O_CLOEXEC) != 0 || pipe2(stdout_pipe, O_CLOEXEC) != 0) {
    PLOG(ERROR) << "pipe2() failed";
    return "";
  }
  close(stdin_pipe[0]);
  int ret = cmdMain(argv, android::aout, android::aerr, stdin_pipe[1], stdout_pipe[1],
                    stdout_pipe[1], RunMode::kLibrary);
  close(stdin_pipe[1]);
  close(stdout_pipe[1]);
  if (ret != 0) {
    LOG(ERROR) << "RunDeviceConfigCmd failed";
  } else if (!android::base::ReadFdToString(stdout_pipe[0], &cmd_output)) {
    LOG(ERROR) << "Failed to read device_config output";
  }
  close(stdout_pipe[0]);
  return cmd_output.c_str();
}

bool GetAppInfo(const char* package_name, ProfcollectAppInfo* info) {
  if (package_name == nullptr || info == nullptr) {
    return false;
  }
  AppInfoCallbackData data = {
      .target_package = package_name,
      .out_info = info,
      .found = false,
  };

  auto callback = [](pkg_info* pkg, void* userdata) -> bool {
    auto* d = static_cast<AppInfoCallbackData*>(userdata);
    if (pkg->name != nullptr && strcmp(pkg->name, d->target_package) == 0) {
      d->out_info->app_id = pkg->uid;
      d->out_info->profileable =
          (pkg->profileable == PKG_PROFILEABLE || pkg->profileable == PKG_PROFILEABLE_FROM_SHELL);
      d->found = true;
      packagelist_free(pkg);
      return false;  // Stop parsing further.
    }
    packagelist_free(pkg);
    return true;
  };

  if (!packagelist_parse_file("/data/system/packages.list", callback, &data)) {
    LOG(ERROR) << "packagelist_parse_file failed";
  }
  return data.found;
}
