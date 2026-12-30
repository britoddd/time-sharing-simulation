# System call `get_cpu_time`

We added a new system call, number 548, to the Ubuntu 7.0 kernel. It reports how much CPU time a process used, in user mode and in kernel mode.

```c
long get_cpu_time(pid_t pid, u64 *utime_ns, u64 *stime_ns);   /* PID 0 = the caller */
```

## How it works

1. `rr_sim` calls `syscall(548, pid, &utime, &stime)`. The CPU changes to kernel mode.
2. The kernel looks up number 548 in its system call table and finds `get_cpu_time`.
3. The function finds the process, reads its CPU time, and copies the 2 values to the program.
4. The program gets `0`, or `-1` and an error in `errno`: `EINVAL` (negative PID), `ESRCH` (no such process) or `EFAULT` (bad pointer).

**Why the kernel code is careful**

- **RCU** (`rcu_read_lock()`): the process can end while we look it up. RCU keeps its data valid during the search.
- **`get_task_struct()`**: it counts us as a user of the process data, so the data stays after the RCU part ends. `put_task_struct()` gives it back. Without it, memory is never freed.
- **`put_user()`**: a program can pass a bad pointer. `put_user()` checks it and returns an error. A direct write could crash the kernel or overwrite its memory. It can sleep, so we call it after the RCU part.

**Why we read the time before the child is reaped:** a child that exited is a zombie, and the kernel still has its data. After `waitpid()` reaps it, the PID does not exist, and the call returns `ESRCH`. So `rr_sim` first looks at the exit with `waitid(... WNOWAIT)`, reads the time, and then calls `waitpid()`.

**Is it necessary?** No. Linux already gives this information in `/proc/<pid>/stat` and `getrusage()`. We made this system call to learn how a kernel works.

## Changed kernel files

All changes are in `kernel/get_cpu_time.patch`: the function (`kernel/sys.c`), its prototype (`include/linux/syscalls.h`), and the table entries for x86_64 (`arch/x86/entry/syscalls/syscall_64.tbl`) and arm64 (`scripts/syscall.tbl`).

## Build and install

Use a virtual machine, and take a snapshot first. You need 25 GB of free disk space. The packages to install are in `KERNEL_REQUIREMENTS.md`, section 7.

```bash
kernel/build_kernel.sh        # takes about an hour, does not install anything
sudo apt install ~/kernel-build/linux-image-*-rr_*.deb ~/kernel-build/linux-headers-*-rr_*.deb
```

Do not install `linux-libc-dev`. In `/etc/default/grub`, set `GRUB_TIMEOUT_STYLE=menu` and `GRUB_TIMEOUT=10`, run `sudo update-grub`, and restart.

## Test

```bash
uname -r                      # must end in -rr
make test_syscall && ./test_syscall
taskset -c 0 ./rr_sim         # shows the table "CPU time from the kernel"
sudo dmesg | grep -E 'BUG|Oops|WARNING'
```

On a normal kernel, `rr_sim` says that the system call is not available and continues without this table.

## Go back

1. Restart. In the GRUB menu, select "Advanced options for Ubuntu", then the kernel that ends in `-generic`. Or restore the snapshot.
2. To remove our kernel, first start the Ubuntu kernel, then run `sudo apt remove linux-image-7.0.14-rr linux-headers-7.0.14-rr`.

Never remove the `-generic` kernels.
