# Requirements: `get_cpu_time` system call for the Linux kernel

## 1. Context

This is part 2 of a university Operating Systems project. Part 1 is the Round Robin simulator in `REQUIREMENTS.md`. **Finish part 1 first**, and keep all its rules.

The rubric gives 40% for "write the program and integrate the modified system call into the kernel". So this part:

1. Adds a **new system call** to the Linux kernel: `get_cpu_time`. It reports how much CPU time a process used.
2. Uses it in the simulator to show how the CPU time was shared.

This file replaces only one rule of `REQUIREMENTS.md`: section 3, "Do not write a kernel system call or change the kernel". Do not edit `REQUIREMENTS.md`.

Students must explain this code in a video. Keep it short and simple.

## 2. Environment

| Item | Value |
| --- | --- |
| OS | Ubuntu 26.04.1 LTS in a virtual machine |
| Kernel | Ubuntu's own 7.0 source, package `linux-source` |
| System call number | **548** |

The design was tested on Ubuntu's `linux-source-7.0.0` package, version `7.0.0-56.56`, on x86_64. It was built with a small kernel config and started in QEMU. It was **not** tested with the full Ubuntu config or on arm64.

## 3. Safety rules

A bad kernel can stop the VM from starting. Follow these rules without exception.

1. Work **only inside the VM**. First run `systemd-detect-virt`. If it prints `none`, stop and tell the user.
2. **Ask the user to take a VM snapshot** before you install the kernel. Wait for a clear "yes".
3. Ask before each of these: installing packages, installing the kernel, changing GRUB, and restarting. Never restart the VM yourself. Tell the user when to do it.
4. **Never remove the original Ubuntu kernel.** It is the way back if the new one does not start.
5. Do not build as root. Use `sudo` only to install.
6. Build on the VM's own disk (for example `~/kernel-build`), not in a shared folder.
7. Your session ends when the VM restarts. Before that, write the current state and the next step in `KERNEL_STATUS.md`. Read this file first when you start again.

## 4. Deliverables

| File | Content |
| --- | --- |
| `kernel/get_cpu_time.patch` | The full kernel change, as one patch |
| `kernel/build_kernel.sh` | Gets the source, applies the patch, configures and builds. It does not install |
| `kernel/test_syscall.c` | The tests from section 9 |
| `rr_sim.c` | Updated to use the system call (section 8) |
| `KERNEL_README.md` | Short: what changed, how to build, install, test, and go back |

Do not put the kernel source or the build output in the project folder.

## 5. System call specification

```c
long get_cpu_time(pid_t pid, u64 *utime_ns, u64 *stime_ns);
```

- `pid`: the process to check. `0` means the calling process.
- `utime_ns`: receives the user mode CPU time, in nanoseconds.
- `stime_ns`: receives the kernel mode CPU time, in nanoseconds.
- The times are for all threads of the process.

| Case | Result |
| --- | --- |
| Success | `0` |
| `pid` is negative | `-1`, `errno = EINVAL` |
| No process with this PID | `-1`, `errno = ESRCH` |
| A pointer is NULL or not valid | `-1`, `errno = EFAULT` |

It must also work for a **stopped** process and for a **zombie** (a process that exited, but that its parent did not reap yet). It only reads data, so root is not necessary. `ps` and `/proc` already show the same information to all users.

## 6. Kernel changes

Change only these files:

| File | Change |
| --- | --- |
| `kernel/sys.c` | The function. Put it directly after `SYSCALL_DEFINE0(getpid)` |
| `include/linux/syscalls.h` | The prototype. Put it after `sys_getpid` |
| `arch/x86/entry/syscalls/syscall_64.tbl` | The table entry for x86_64 |
| `scripts/syscall.tbl` | The table entry for arm64. Same line |

Table entry, as the last line of both tables (use tabs):

```text
548	common	get_cpu_time		sys_get_cpu_time
```

Numbers 512 to 547 are reserved in the x86 table. 548 is the first free number after them. It is also free in the arm64 table.

Prototype:

```c
asmlinkage long sys_get_cpu_time(pid_t pid, u64 __user *utime_ns,
				 u64 __user *stime_ns);
```

Tested reference function:

```c
/*
 * get_cpu_time - report the CPU time that a process has used
 * @pid: process ID, or 0 for the calling process
 * @utime_ns: where to store the user mode time, in nanoseconds
 * @stime_ns: where to store the kernel mode time, in nanoseconds
 */
SYSCALL_DEFINE3(get_cpu_time, pid_t, pid, u64 __user *, utime_ns,
		u64 __user *, stime_ns)
{
	struct task_struct *task;
	u64 utime, stime;

	if (pid < 0)
		return -EINVAL;

	/* RCU keeps the task valid while we look it up. */
	rcu_read_lock();
	task = pid ? find_task_by_vpid(pid) : current;
	if (task)
		get_task_struct(task);
	rcu_read_unlock();

	if (!task)
		return -ESRCH;

	thread_group_cputime_adjusted(task, &utime, &stime);
	put_task_struct(task);

	/* put_user() checks the user pointers. Never use *utime_ns directly. */
	if (put_user(utime, utime_ns) || put_user(stime, stime_ns))
		return -EFAULT;

	return 0;
}
```

Rules that prevent kernel crashes:

- Never read or write a user pointer directly. Use `put_user()`.
- Each `get_task_struct()` needs exactly one `put_task_struct()`.
- Do not call `put_user()` inside `rcu_read_lock()`, because it can sleep.

## 7. Build and install

### Prepare

1. Check the free disk space with `df -h ~`. If less than 25 GB is free, stop and tell the user. This is a safe margin, not a measured value.
2. Check Secure Boot with `mokutil --sb-state`. If it is on, the new kernel is not signed and will not start. Ask the user to turn it off in the VM settings.
3. Install the packages:

```bash
sudo apt install build-essential flex bison bc libelf-dev libdw-dev libssl-dev \
  dwarves debhelper rsync kmod cpio gawk python3 linux-source
```

4. Extract `/usr/src/linux-source-7.0.0.tar.bz2` in `~/kernel-build`, then apply the patch.

### Configure

1. Copy the config of the running Ubuntu kernel: `cp /boot/config-$(uname -r) .config`
2. Change these settings:

```bash
./scripts/config --set-str SYSTEM_TRUSTED_KEYS "" \
  --set-str SYSTEM_REVOCATION_KEYS "" \
  --set-str LOCALVERSION "-rr" \
  -d DEBUG_INFO_DWARF5 -e DEBUG_INFO_NONE
make olddefconfig
```

- The Ubuntu config needs 2 certificate files in `debian/` that are **not** in the `linux-source` package. If the 2 key settings are not empty, the build fails.
- Without debug information, the build is faster and uses less disk space.

3. The Ubuntu config builds more than 6,000 modules. To save time, build only the modules that the VM uses now:

```bash
yes "" | make LSMOD=<(lsmod) \
  LMC_KEEP="drivers/usb:drivers/gpu:drivers/net:drivers/virtio:fs:net" localmodconfig
```

If the new kernel then has a missing driver, start the Ubuntu kernel, and build again without `localmodconfig`.

4. Check that `make -s kernelrelease` prints a version that ends in `-rr`.

### Build and install

1. Build a fast test first: `make kernel/sys.o`. Fix all warnings from our code.
2. Build the packages: `make -j"$(nproc)" bindeb-pkg`. This can take a long time. Write the output to a log file and check it from time to time.
3. After the user agrees, install **only** `linux-image-*-rr_*.deb` and `linux-headers-*-rr_*.deb` with `sudo apt install ./...`. Do **not** install `linux-libc-dev`, because it replaces a system package.
4. Make the GRUB menu visible, so that the user can select the old kernel: in `/etc/default/grub`, set `GRUB_TIMEOUT_STYLE=menu` and `GRUB_TIMEOUT=10`, then run `sudo update-grub`. Save a copy of the file first.
5. Write `KERNEL_STATUS.md`, and ask the user to restart the VM.
6. After the restart, `uname -r` must end in `-rr`.

### Go back

Start the Ubuntu kernel from the GRUB menu ("Advanced options for Ubuntu"), or restore the snapshot. Write these steps in `KERNEL_README.md`.

## 8. Changes in the simulator

- Call it with `syscall(548, pid, &utime, &stime)`. Put the number in one `#define`.
- At the start, test it with PID 0. If it returns `ENOSYS`, the program runs on a normal kernel. Print one line about this, skip the kernel results, and **continue normally**. All tests of `REQUIREMENTS.md` must still pass on both kernels.
- **Read the time of a child before you reap it.** After `waitpid()` reaps it, the PID does not exist, and the system call returns `ESRCH`.
  1. Look at the event without reaping: `waitid(..., WEXITED | WSTOPPED | WNOWAIT)`. In the main loop, also use `WNOHANG`, and set `si_pid` to 0 before each call.
  2. If the child exited, call `get_cpu_time`.
  3. Then call `waitpid()` as before.
- Do this in **both** places that can see an exit: the `SIGCHLD` loop and the preemption step.
- After the results table, print this extra table:

| Column | Meaning |
| --- | --- |
| Kernel user | `utime`, in ms |
| Kernel system | `stime`, in ms |
| Kernel total | `utime + stime` |
| Simulator running | Total time that the process was RUNNING, measured by the simulator |
| CPU share | Kernel total / sum of all kernel totals, in % |

- Do not change the CSV format.

## 9. Tests

`test_syscall.c` prints PASS or FAIL for each case, and exits with 0 only if all pass:

1. PID 0 (itself): success.
2. PID -5: `EINVAL`.
3. A PID that does not exist: `ESRCH`.
4. NULL pointer: `EFAULT`.
5. A kernel address as the pointer (`0xffffffff81000000`): `EFAULT`, and no crash.
6. A stopped child that used about 500 ms of CPU: total between 450 and 550 ms.
7. The same child as a zombie, after about 700 ms: total between 650 and 750 ms.
8. The same child after it is reaped: `ESRCH`.

Then check these:

9. `taskset -c 0 ./rr_sim --mode=sim --quantum=100` shows the kernel table. The prototype gave these results:

| Process | CPU burst total in the config | Kernel total | Simulator running |
| --- | --- | --- | --- |
| `compile` | 2500 ms | 2501 ms | 2525 ms |
| `encode` | 2000 ms | 2001 ms | 2019 ms |
| `filecopy` | 240 ms | 243 ms | 244 ms |
| `editor` | 50 ms | 53 ms | 53 ms |

`compile` and `encode` must be within 5% of the config value. Compare only the **total**. The split between user and system time is different on each machine.

10. After all tests, `sudo dmesg` shows no `BUG`, `Oops`, or `WARNING` from `get_cpu_time`.
11. On the original Ubuntu kernel, `rr_sim` still works and says that the system call is not available.

## 10. For the video

`KERNEL_README.md` must explain these points in simple English, with a maximum of one page:

- The path of the call: `rr_sim` -> `syscall(548, ...)` -> kernel table -> `get_cpu_time` -> result.
- Why the kernel uses `put_user()`, RCU, and `get_task_struct()`.
- Why the time must be read before the child is reaped.
- That Linux already gives this information in other ways (`/proc/<pid>/stat`, `getrusage()`). The new system call is for learning.

Commands to show: `uname -r`, `./test_syscall`, and `./rr_sim`.

## 11. Order of work

1. Safety checks (section 3) and preparation.
2. Make the patch, then build `kernel/sys.o`.
3. Write `test_syscall.c` and update `rr_sim.c`. Check that `rr_sim` still works on the normal kernel.
4. Configure and build the kernel packages.
5. **Stop.** Ask for the snapshot and for permission. Then install.
6. **Stop.** Ask the user to restart.
7. Run all tests from section 9 and show the real output.
8. Write `KERNEL_README.md`.
