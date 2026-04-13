# memcg-stress

## Build
`$ m memcg-stress`

## Push binary to device
`$ adb push $OUT/system/bin/memcg-stress /data/local/tmp`

## Find an app's UID and PID
```
$ adb shell pm list packages -U | grep launcher
package:com.android.launcher3 uid:10086
$ adb shell pidof com.android.launcher3
3096
```

## Or find an unfrozen app cgroup to target
```
$ adb shell 'find /sys/fs/cgroup/apps -path "*pid_*" -name cgroup.freeze -exec grep -q 0 {} \; -print'
/sys/fs/cgroup/apps/uid_10027/pid_2874/cgroup.freeze
/sys/fs/cgroup/apps/uid_10063/pid_3820/cgroup.freeze
/sys/fs/cgroup/apps/uid_10116/pid_3337/cgroup.freeze
/sys/fs/cgroup/apps/uid_10114/pid_3389/cgroup.freeze
/sys/fs/cgroup/apps/uid_10086/pid_3096/cgroup.freeze
/sys/fs/cgroup/apps/uid_10082/pid_3239/cgroup.freeze
/sys/fs/cgroup/apps/uid_10090/pid_2724/cgroup.freeze
/sys/fs/cgroup/apps/uid_10117/pid_4112/cgroup.freeze
```

## Read the current memcg charge
```
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 38764544
file 479232
shmem 16384
41410560
```

## Run memcg-stress for launcher: UID 10086 and PID 3096
Allocate 600 MiB of anonymous memory, 200 MiB of file memory, and 100 MiB of shmem.

*(Note: You can pass `0` for any of the memory size arguments to skip allocating that type of
memory. For example, `memcg-stress 10086 3096 600M 0 0` allocates only anonymous memory.)*

```
$ adb shell /data/local/tmp/memcg-stress 10086 3096 600M 200M 100M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
```

## Check the memcg charge again
```
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 38764544
file 98304
shmem 16384
41213952
```
Not much difference! memcg-stress was the process allocating the memory, but it's no longer
running, and its memory has been reclaimed.

## Have memcg-stress allocate then sleep
memcg-stress will allocate and then sleep without exiting with the sleep argument ("-s").
Background memcg-stress and read the memcg charge while it's still running.
```
$ adb shell /data/local/tmp/memcg-stress -s 10086 3096 600M 200M 100M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
^Z
[1]+  Stopped                    run_tool_with_logging "ADB" $ADB "${@}"
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 653545472
file 314884096
shmem 104873984
973504512
```

## Have memcg-stress "retouch" the memory it allocates

If reclaim happens the memcg charge may decrease. We can simulate reclaim with memory.reclaim.
```
$ adb shell "echo 1G > /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.reclaim"
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 0
file 159744
shmem 0
4939776
```

As processes in pid_3096 continue to run, the memory will be refaulted and the charge will reappear.
This can be simulated by using memcg-stress with the retouch argument ("-r").

```
$ fg
run_tool_with_logging "ADB" $ADB "${@}"
^C
$ adb shell /data/local/tmp/memcg-stress -r 10086 3096 600M 200M 100M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
^Z
[1]+  Stopped                    run_tool_with_logging "ADB" $ADB "${@}"
$ bg
[1]+ run_tool_with_logging "ADB" $ADB "${@}" &
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 629170176
file 314789888
shmem 104857600
949506048
$ adb shell "echo 1G > /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.reclaim"
$ adb shell 'grep -e "^anon " -e "^file " -e "^shmem " /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current'
anon 629157888
file 314785792
shmem 104857600
949055488
```
The memory was reclaimed, but refaulted by memcg-stress almost immediately.
