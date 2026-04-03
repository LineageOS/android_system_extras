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
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 14753792
file 114688
17055744
```

## Run memcg-stress for launcher: UID 10086 and PID 3096
Allocate 600 MiB of anonymous memory, and 200 MiB of file memory.
```
$ adb shell /data/local/tmp/memcg-stress 10086 3096 600M 200M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
```


## Check the memcg charge again
```
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 14753792
file 131072
17604608
```
Not much difference! memcg-stress was the process allocating the memory, but it's no longer
running, and its memory has been reclaimed.

## Have memcg-stress allocate then sleep
memcg-stress will allocate and then sleep without exiting with the sleep argument ("-s").
Background memcg-stress and read the memcg charge while it's still running.
```
$ adb shell /data/local/tmp/memcg-stress -s 10086 3096 600M 200M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
^Z
[1]+  Stopped                    run_tool_with_logging "ADB" $ADB "${@}"
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 643899392
file 210067456
858693632
```

## Have memcg-stress "retouch" the memory it allocates

If reclaim happens the memcg charge may decrease. We can simulate reclaim with memory.reclaim.
```
$ adb shell "echo 1G > /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.reclaim"
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 0
file 0
4448256
```

As processes in pid_3096 continue to run, the memory will be refaulted and the charge will reappear.
This can be simulated by using memcg-stress with the retouch argument ("-r").

```
$ fg
run_tool_with_logging "ADB" $ADB "${@}"
^C
$ adb shell /data/local/tmp/memcg-stress -r 10086 3096 600M 200M
Performing cgroup migration to: "/sys/fs/cgroup/apps/uid_10086/pid_3096"
^Z
[1]+  Stopped                    run_tool_with_logging "ADB" $ADB "${@}"
$ bg
[1]+ run_tool_with_logging "ADB" $ADB "${@}" &
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 629161984
file 209928192
843595776
$ adb shell "echo 1G > /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.reclaim"
$ adb shell "head -n2 /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.stat; \
  cat /sys/fs/cgroup/apps/uid_10086/pid_3096/memory.current"
anon 629153792
file 209760256
843501568
```
The memory was reclaimed, but refaulted by memcg-stress almost immediately.