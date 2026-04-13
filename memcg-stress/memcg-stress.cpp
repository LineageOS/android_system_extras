/*
 *  Copyright 2026 Google, Inc
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
 */

#include <fcntl.h>
#include <getopt.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include <android-base/file.h>
#include <android-base/parseint.h>
#include <cutils/android_filesystem_config.h>

namespace {

const char CGROUP_ROOT[] = "/sys/fs/cgroup/";

bool isSystemApp(uid_t uid) {
    return (uid % AID_USER_OFFSET) < AID_APP_START;
}

std::filesystem::path generateCgroupPath(uid_t uid, pid_t pid) {
    std::filesystem::path path = CGROUP_ROOT;
    if (isSystemApp(uid)) path /= "system";
    else                  path /= "apps";
    path /= "uid_" + std::to_string(uid);
    path /= "pid_" + std::to_string(pid);

    return path;
}

void usage(const char* progname) {
    std::cerr << "Usage: " << progname << " [options] <UID> <PID> <Anon bytes> <File bytes> "
              << "<Shmem bytes>\n"
              << "Allocate memory inside an existing memory cgroup (memcg). Allocations may cause\n"
              << "memcg limits to be exceeded, resulting in reclaim, throttling, or kills.\n"
              << "Passing 0 for any of the byte arguments will skip allocating that type of memory."
              << "\n"
              << "Options:\n"
              << "  -s, --sleep      Sleep when done instead of exiting (keeps charge applied).\n"
              << "                   The user must terminate the program manually (ctrl + c).\n"
              << "  -r, --retouch    Continually retouch memory to exercise swap/refault.\n"
              << "                   The user must terminate the program manually (ctrl + c).\n"
              << "  -h, --help       Show this help\n";
}

void touch_all(char* vm, size_t size, bool opt_retouch) {
    const int pagesize = getpagesize();
    do {
        for(char* p = vm; p - vm < size; p += pagesize) *p = 42;

        if (opt_retouch) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    } while (opt_retouch);
}

} // anonymous namespace

int main(int argc, char** argv) {
    static struct option long_options[] = {
        {"sleep",   no_argument, 0, 's'},
        {"retouch", no_argument, 0, 'r'},
        {"help",    no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    bool opt_sleep = false;
    bool opt_retouch = false;
    int c;
    while ((c = getopt_long(argc, argv, "srh", long_options, nullptr)) != -1) {
        switch (c) {
            case 's': opt_sleep = true; break;
            case 'r': opt_retouch = true; break;
            case 'h': usage(argv[0]); return EXIT_SUCCESS;
            default:  usage(argv[0]); return EXIT_FAILURE;
        }
    }

    if (argc - optind < 5) {
        std::cerr << "Error: Missing required arguments." << std::endl;
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    if (opt_sleep && opt_retouch) {
        std::cerr << "Cannot sleep and retouch simultaneously" << std::endl;
        return EXIT_FAILURE;
    }

    uid_t uid;
    pid_t pid;
    size_t anon, file, shmem;

    if (!android::base::ParseUint(argv[optind], &uid) ||
        !android::base::ParseInt(argv[optind + 1], &pid) || pid < 0 ||
        !android::base::ParseByteCount(argv[optind + 2], &anon) ||
        !android::base::ParseByteCount(argv[optind + 3], &file) ||
        !android::base::ParseByteCount(argv[optind + 4], &shmem)) {
        std::cerr << "Error: Invalid arguments." << std::endl;
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    std::filesystem::path cgroup = generateCgroupPath(uid, pid);
    std::cout << "Performing cgroup migration to: " << cgroup << std::endl;

    if (std::string frozen; android::base::ReadFileToString(cgroup / "cgroup.freeze", &frozen)) {
        if (frozen.starts_with("1")) {
            std::cerr << "Cgroup is frozen. Cannot run " << argv[0] << " inside of it.\n"
                      << "You can try manually unfreezing by writing \"0\" to: "
                      << cgroup / "cgroup.freeze" << std::endl;
            return EXIT_FAILURE;
        }
    } else {
        std::perror("Warning: Cannot read frozen state of cgroup. Process may hang.");
    }

    if (!android::base::WriteStringToFile(std::to_string(getpid()), cgroup / "cgroup.procs")) {
        std::perror("Cgroup migration failed");
        return EXIT_FAILURE;
    }

    std::thread anon_thread;
    if (anon) {
        char* vm = reinterpret_cast<char*>(
                mmap(NULL, anon, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        if (vm == MAP_FAILED) {
            std::perror("mmap");
            return EXIT_FAILURE;
        }

        anon_thread = std::thread(touch_all, vm, anon, opt_retouch);
    }

    std::thread file_thread;
    if (file) {
        char tmpfile_path[] = "/data/local/tmp/";
        android::base::unique_fd fd(open(tmpfile_path, O_TMPFILE | O_RDWR, S_IRUSR | S_IWUSR));
        if (!fd.ok()) {
            std::perror("open");
            return EXIT_FAILURE;
        }

        if (ftruncate(fd.get(), file) == -1) {
            std::perror("ftruncate");
            return EXIT_FAILURE;
        }

        char* vm = reinterpret_cast<char*>(
            mmap(NULL, file, PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0));
        if (vm == MAP_FAILED) {
            std::perror("mmap");
            return EXIT_FAILURE;
        }

        file_thread = std::thread(touch_all, vm, file, opt_retouch);
    }

    std::thread shmem_thread;
    if (shmem) {
        android::base::unique_fd fd(memfd_create("memcg-stress-shmem", MFD_CLOEXEC));
        if (!fd.ok()) {
            std::perror("memfd_create");
            return EXIT_FAILURE;
        }

        if (ftruncate(fd.get(), shmem) == -1) {
            std::perror("ftruncate");
            return EXIT_FAILURE;
        }

        char* vm = reinterpret_cast<char*>(
            mmap(NULL, shmem, PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0));
        if (vm == MAP_FAILED) {
            std::perror("mmap");
            return EXIT_FAILURE;
        }

        shmem_thread = std::thread(touch_all, vm, shmem, opt_retouch);
    }

    if (anon_thread.joinable()) anon_thread.join();
    if (file_thread.joinable()) file_thread.join();
    if (shmem_thread.joinable()) shmem_thread.join();

    if (opt_sleep) pause();

    return EXIT_SUCCESS;
}
