# Video script: Round Robin time-sharing simulator

Speakers: **A**, **B** and **C**. Replace the letters with your names.

- **Say** text is what you speak. Use your own words where you can.
- **Do** text is what you show or type.
- The times assume about 130 words per minute, plus time for the commands.

| Scene | Speaker | Topic | Start | Length |
| --- | --- | --- | --- | --- |
| 1 | A | Introduction | 0:00 | 0:50 |
| 2 | A | Processes and states | 0:50 | 0:45 |
| 3 | A | The first run | 1:35 | 0:50 |
| 4 | B | The child process | 2:25 | 0:45 |
| 5 | B | Signals | 3:10 | 0:40 |
| 6 | B | The main loop | 3:50 | 0:45 |
| 7 | C | Round Robin | 4:35 | 0:55 |
| 8 | C | The race condition | 5:30 | 1:10 |
| 9 | A | Demo: real processes, similar results | 6:40 | 1:00 |
| 10 | B | Which quantum is best? | 7:40 | 0:45 |
| 11 | A | Our own system call | 8:25 | 1:35 |
| 12 | C | Conclusion | 10:00 | 0:40 |
| | | **End** | **10:40** | |

## Before you record

1. Start the VM with our kernel. `uname -r` must print `7.0.14-rr`. If not, restart and select it in the GRUB menu.
2. Build the programs and check them: `make all test_syscall`, then `make test`. The last line must be `All checks passed.` Check 4 compares real times, so a short pause of the VM can make it fail. Close other programs and run it again.
3. Open 2 terminals in the project folder, with a large font.
4. Open `rr_sim.c` in an editor that shows line numbers, for example `nano -l rr_sim.c`.
5. Delete old results: `rm -f results.csv`
6. Practice scene 9 once. The run takes only 5 seconds, so it goes fast.

---

## Scene 1: Introduction (Speaker A)

**Do:** show the title or your faces, then the project folder.

**Say:**

> Hello. We are A, B and C, and this is our Operating Systems project. We made a program in C that simulates a time-sharing system with signals and timers.
>
> A computer often has more processes than CPUs. Time sharing gives each process the CPU for a short time, and then it is the turn of the next one. This is so fast that all programs seem to run at the same time.
>
> Our program has one parent process, the scheduler. It creates four child processes, and it shares one CPU between them with Round Robin.

## Scene 2: Processes and states (Speaker A)

**Do:** show `rr_sim.c` line 41 (`CONFIG`), then line 75 (`enum state`).

**Say:**

> These are our four processes. Compile and encode only compute, so they always want the CPU. Filecopy computes for 30 milliseconds and then waits for the disk. Editor is like a text editor. It needs only 5 milliseconds, and then it waits for the user.
>
> Each process has a state. A new process becomes ready. When it gets the CPU, it is running. When its time is over, it goes back to ready. When it starts I/O, it is waiting. At the end, it is terminated.

## Scene 3: The first run (Speaker A)

**Do:** in terminal 1:

```bash
taskset -c 0 ./rr_sim | tee /tmp/run.txt
head -12 /tmp/run.txt
```

For the last paragraph, show `visuals/1_first_second.png`.

**Say:**

> Let us run it. Taskset keeps everything on one CPU core. The time slice, also called the quantum, is 100 milliseconds.
>
> Look at the first lines. Compile starts at zero. At 100 milliseconds its time is over, and filecopy gets the CPU. At 130, filecopy starts its I/O, so compile continues immediately. The CPU does not wait for the disk.
>
> At 180, filecopy is ready again, but it runs only at 230. In our Round Robin, only the timer can take the CPU away. This wait of about 50 milliseconds is called the wake-up delay.

## Scene 4: The child process (Speaker B)

**Do:** show line 336 (`run_child`). Point at `raise(SIGSTOP)`, `cpu_burst` and `SIGUSR1`.

**Say:**

> This is the code of each child. First, it stops itself with SIGSTOP. It waits there until the scheduler gives it the CPU.
>
> Then it does a CPU burst. This is real work: it searches for prime numbers. We measure it with the CPU clock of the process, so the time while it is stopped does not count.
>
> After the burst, it sends SIGUSR1 to the parent. This means: I am starting I/O. When the I/O is done, it stops itself again and waits for its next turn.

## Scene 5: Signals (Speaker B)

**Do:** show line 212 (`on_sigint` and the other handlers).

**Say:**

> The parent and the children communicate only with signals. The parent sends SIGCONT to start a child, and SIGSTOP to stop it. The timer sends SIGALRM every 10 milliseconds. And the kernel sends SIGCHLD when a child stops or exits.
>
> These are the signal handlers. They only set a flag. A signal can interrupt the program at any point, for example in the middle of a queue change. So it is not safe to do the real work here.

## Scene 6: The main loop (Speaker B)

**Do:** show line 701 (`run_scheduler`). Point at `sigsuspend`, the four `if` blocks, then `dispatch_next`.

**Say:**

> The real work happens here, in the main loop. The parent sleeps in sigsuspend until a signal comes. So it does not waste CPU time.
>
> Then it checks the flags, always in the same order: Ctrl C, start of I/O, child stopped or exited, and the timer. At the end, if the CPU is free, it starts the next process.
>
> The signals are blocked outside of sigsuspend. Without this, a signal could come after the check but before the sleep, and the parent would react too late.

## Scene 7: Round Robin (Speaker C)

**Do:** show line 128 (the queue), line 674 (`handle_tick`), then line 506 (`dispatch_next`).

**Say:**

> Now the Round Robin part. The ready queue is first in, first out. A process that becomes ready always goes to the end.
>
> This function runs on each timer tick. It counts the ticks of the running process. With a quantum of 100 milliseconds, the turn is over after 10 ticks. If nobody else is ready, the process keeps the CPU, and we start to count again.
>
> And this function starts the next process. It takes the first one from the queue and sends SIGCONT to it. It also counts the context switches.

## Scene 8: The race condition (Speaker C)

**Do:** in terminal 1, start `make test`. It runs for about 30 seconds. While it runs, show line 582 (`preempt_running`). Point at `SIGSTOP`, `wait_for_child` and `take_pending_sigusr1`.

**Say:**

> I start our automatic tests now, and explain the most difficult part while they run.
>
> The quantum of a process can end at the same moment that it says: I am starting I/O. This is a race condition. If the parent then puts it in the ready queue, the parent has the wrong state, and the program can wait forever.
>
> Our solution has two steps. First, we stop the child and wait until it is really stopped. Now it cannot send anything new. Then we check if a SIGUSR1 is already there. If yes, the process is waiting, and we let its I/O continue. If no, it goes to the ready queue.

**Do:** go back to terminal 1 and show the end of the test output. Wait until it is finished.

**Say:**

> All tests passed. One test makes this race happen on purpose. Here you see how many times our program handled it.

## Scene 9: Demo: real processes, similar results (Speaker A)

**Do:** first start this in terminal 2. It shows errors until the simulator runs. That is normal.

```bash
watch -n 0.2 'ps -o pid,stat,comm --ppid $(pgrep -o rr_sim)'
```

Then in terminal 1:

```bash
taskset -c 0 ./rr_sim | tee /tmp/run2.txt
```

**Say:** (while the processes run)

> I run the simulator again. On this side you see the real process states in Linux. R is running, T is stopped by our scheduler, and S is waiting for I/O.

**Do:** compare this run with the run from scene 3. In terminal 1:

```bash
grep -hE 'Turnaround|^Average|^Context' /tmp/run.txt /tmp/run2.txt
```

Each run prints its averages and its number of context switches.

**Say:**

> Now I compare this run with our first run. The averages and the number of context switches are close, but not exactly the same.
>
> The waits of the editor are random, but the random numbers always start from the same seed. So each run plans the same waits. The times still change by some milliseconds, because these are real processes, and sometimes this changes the order of two events. But the results stay close, so it is fair to compare different quantum values.

## Scene 10: Which quantum is best? (Speaker B)

**Do:** close `watch` with Ctrl+C. In terminal 1:

```bash
for q in 20 100 500; do taskset -c 0 ./rr_sim --quantum=$q --csv=results.csv > /dev/null; done
cut -d, -f1,7,9 results.csv
```

This takes about 15 seconds. You can cut this wait from the video.

Then show `visuals/3_compare_time_slices.png`, and `visuals/4_trade_off.png` for the second paragraph.

**Say:**

> Finally, we compare three quantum values. The columns are the quantum, the average delay of the editor, and the number of context switches.
>
> With 20 milliseconds, the editor waits only about 33 milliseconds, but there are 232 context switches. With 500 milliseconds, there are only 22 switches, but the editor waits about 265 milliseconds. A user would notice that.
>
> So there is no perfect value. A short quantum is good for interactive programs. A long quantum has less overhead.

## Scene 11: Our own system call (Speaker A)

**Do:** show `kernel/get_cpu_time.patch` line 13 (`SYSCALL_DEFINE3`). Point at `rcu_read_lock`, `get_task_struct` and `put_user`.

**Say:**

> We also changed the Linux kernel. We added a new system call, get CPU time, with the number 548. It reports how much CPU time a process used.
>
> A program calls this number, and the kernel finds our function in its system call table. The function finds the process and reads its CPU time. RCU and get task struct keep the process data valid while we use it. Put user copies the result to the program. It checks the address first, so a bad pointer gives an error and not a kernel crash.

**Do:** in terminal 1:

```bash
uname -r
./test_syscall
```

**Say:**

> This is our own kernel, and all tests of the system call pass.

**Do:** show `rr_sim.c` line 555 (`wait_for_child`), then the last table of the first run:

```bash
tail -6 /tmp/run.txt
```

**Say:**

> Our simulator uses it when a child exits. It must read the time before it calls waitpid, because after that the process does not exist any more.
>
> Here is the result. The kernel measured about 2500 milliseconds for compile. That is the value in our configuration, and it is very close to the time that our simulator measured.
>
> Linux already gives this information in other ways, for example in the proc folder. We made our own system call to learn how the kernel works.

## Scene 12: Conclusion (Speaker C)

**Do:** show `visuals/2_full_run.png`, or your faces.

**Say:**

> To summarize: we used a timer to measure the time slice, and signals to stop and continue real processes. We also learned that the correct order of these steps is very important, because signals can arrive at any moment. And we added our own system call to the kernel.
>
> Linux still does the real scheduling. Our program only decides which of its children is allowed to run. Thank you for watching.
