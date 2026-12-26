# Requirements: Round Robin time-sharing simulator (C, Linux)

## 1. Context

This is a university Operating Systems project. The task from the lecturer:

> Simulate a time-sharing system by using signals and timers. Code in C. Submit the code, the executable, and a video that demonstrates the program and explains how the code works.

Students must explain every part of this code in a video. So **simple, readable code is more important than clever code**.

One parent process is the scheduler. It creates child processes with `fork()` and shares the CPU between them with Round Robin (RR). It controls only its own children, never other programs on the system.

## 2. Deliverables

| File | Content |
| --- | --- |
| `rr_sim.c` | The full program in one C file |
| `Makefile` | Targets: `all`, `clean`, `test` |
| `test.sh` | The automatic checks from section 11 |
| `README.md` | Short: how to build, run, and do the live demo |

- Language: C11 with `#define _GNU_SOURCE`. Not C++. No external libraries.
- Build: `gcc -std=c11 -Wall -Wextra -O2 -o rr_sim rr_sim.c` with **zero warnings**.
- Target: a Linux VM. If the current machine is not Linux, say so. Do not port the program to another OS.
- Use short functions with clear names. Comments must explain *why*, in simple English.

## 3. Out of scope

- **Do not write a kernel system call or change the kernel.** The rubric mentions one, but the lecturer has not confirmed it. Do not start this part unless the user asks for it.
- No priorities, no MLFQ, no I/O boost. This is pure RR.
- No GUI, no `ncurses`, no threads.

## 4. Workload

Keep these values in **one config array** at the top of the file.

| Name | Type | Arrives at | CPU burst | Wait after each burst | Bursts |
| --- | --- | --- | --- | --- | --- |
| `compile` | CPU-bound | 0 ms | 2500 ms | none | 1 |
| `encode` | CPU-bound | 200 ms | 2000 ms | none | 1 |
| `filecopy` | I/O-bound | 100 ms | 30 ms | 50 ms | 8 |
| `editor` | Interactive | 300 ms | 5 ms | 200 to 400 ms, random | 10 |

- A CPU burst is **real computation** (for example, a prime number check), never a sleep.
- Measure a burst with `CLOCK_PROCESS_CPUTIME_ID`. Then the time while the child is stopped does not count.
- There is no wait after the last burst. The child exits.

## 5. Command line

| Option | Default | Meaning |
| --- | --- | --- |
| `--mode=sim\|live` | `sim` | How children wait (section 8) |
| `--quantum=MS` | `100` | Time slice. Must be a positive multiple of the tick |
| `--tick=MS` | `10` | Timer period |
| `--seed=N` | `42` | Seed for the random waits |
| `--csv=FILE` | off | Append one result line. Write the header if the file is new or empty |
| `--help` | | Print the usage |

For a bad option or value, print a clear message to `stderr` and exit with code 2.

## 6. Process states and signals

States: `NEW -> READY -> RUNNING -> (READY | WAITING | TERMINATED)` and `WAITING -> READY`.

| Event | Mechanism | Parent action |
| --- | --- | --- |
| Timer tick | Periodic `setitimer(ITIMER_REAL)` sends `SIGALRM` | Admit arrived processes, count the quantum |
| Quantum ends | Parent sends `SIGSTOP` | RUNNING -> READY, end of the queue |
| Dispatch | Parent sends `SIGCONT` | Head of the queue -> RUNNING |
| Child starts I/O | Child sends `SIGUSR1` to the parent, then waits | RUNNING -> WAITING, CPU is free |
| I/O is done | Child calls `raise(SIGSTOP)`, parent gets `SIGCHLD` | WAITING -> READY, end of the queue |
| Child exits | `SIGCHLD` + `waitpid()` | -> TERMINATED |
| Ctrl+C | `SIGINT` | Clean up, print a short message, exit with code 130 |

RR rules:

- The ready queue is a circular FIFO. A process that becomes ready always goes to the **end**.
- Only the timer preempts. An arriving or waking process never preempts the running process.
- If the quantum ends and the queue is empty, the running process keeps the CPU. **Reset its tick counter to 0**, or it can never be preempted later.
- If the CPU is free and the queue is not empty, dispatch immediately. Do not wait for the next tick.

## 7. Implementation rules

These rules prevent real bugs. Follow all of them.

### Parent

1. Install handlers with `sigaction()`. **Handlers only set `volatile sig_atomic_t` flags.** No `printf`, `malloc`, or queue changes in a handler. Use `SA_SIGINFO` for `SIGUSR1` to get `si_pid`.
2. Block `SIGALRM`, `SIGCHLD`, `SIGUSR1` and `SIGINT` before `fork()`. The main loop checks the flags while the signals are blocked, then sleeps in `sigsuspend()`. No busy waiting.
3. Handle the flags in this order: `SIGINT`, `SIGUSR1`, `SIGCHLD`, `SIGALRM`. Then dispatch if the CPU is free.
4. Signals can merge. For `SIGCHLD`, loop `waitpid(-1, &st, WNOHANG | WUNTRACED)` until it returns 0 or less.
5. Call `fflush(stdout)` before each `fork()`. After each `fork()`, confirm with `waitpid(pid, &st, WUNTRACED)` that the child stopped.
6. Start the clock and the timer only after all children exist and are stopped.

### Preemption race (important)

A child can send `SIGUSR1` at the same moment that the parent decides to preempt it. If the parent then puts the child in READY, the simulation can **hang forever**. This was reproduced in a prototype. Preempt in exactly this order:

1. `kill(pid, SIGSTOP)`, then blocking `waitpid(pid, &st, WUNTRACED)`.
2. If `st` shows that the child exited, mark it TERMINATED and stop here.
3. The child is now stopped, so any `SIGUSR1` that it sent is already pending. Check with `sigtimedwait()` for `SIGUSR1` with a zero timeout.
4. If a `SIGUSR1` was pending, the child was starting I/O. Mark it WAITING and send `SIGCONT`, so that it can do its I/O. This is the **only** case where a WAITING process gets `SIGCONT`.
5. If not, mark it READY and put it at the end of the queue.

### Child

1. Before `raise(SIGSTOP)`: reset the inherited handlers to default, ignore `SIGINT`, then restore the old signal mask.
2. Call `prctl(PR_SET_PDEATHSIG, SIGKILL)`. Then no child stays alive if the parent is killed.
3. Then loop: CPU burst -> `SIGUSR1` to the parent -> wait -> `raise(SIGSTOP)`. Leave the loop after the last burst and call `_exit(0)`.

### Cleanup

On every exit path: kill and reap all children, and remove the FIFO and the temporary files. Check the return value of each system call that can fail.

## 8. Modes

Only the **wait** changes. The processes and CPU bursts are the same in both modes.

| Process | `sim` | `live` |
| --- | --- | --- |
| `filecopy` | `nanosleep()` | Write 1 MB to a temporary file, then `fsync()` |
| `editor` | `nanosleep()`, random length | `read()` one line from the FIFO `/tmp/rr_input` |

- `sim`: use `rand_r()` with `seed + process index`, so each run has the same waits.
- `live`, file: create it in the **current directory**, not in `/tmp`. On some systems `/tmp` is in RAM, and then `fsync()` does no disk work.
- `live`, FIFO: remove an old FIFO first, then use `mkfifo()`. Open it once with `O_RDWR` and keep it open during the full run, because typed data is lost when the last file descriptor closes. Read **one byte at a time** until `\n`, so that fast typing does not lose lines.
- `live`: at the start, tell the user to run `cat > /tmp/rr_input` in a second terminal, and that the editor needs 9 lines to finish.

## 9. Output

Use `CLOCK_MONOTONIC`, in ms since the start. Print only from the main loop.

**Live log**, one line for each state change:

```text
[   0 ms] ARRIVE    compile   NEW -> READY
[   0 ms] DISPATCH  compile   READY -> RUNNING
[ 100 ms] PREEMPT   compile   RUNNING -> READY (quantum ended)
[ 130 ms] BLOCK     filecopy  RUNNING -> WAITING (I/O)
[ 180 ms] IO-DONE   filecopy  WAITING -> READY
[ 900 ms] EXIT      filecopy  RUNNING -> TERMINATED
```

**Gantt chart** at the end, with idle time: `| compile 0-100 | filecopy 100-130 | idle 130-150 | ...`. Break long lines at about 100 characters. Record the segments from **timestamps**, not from ticks. An editor burst (5 ms) is shorter than one tick (10 ms), so tick sampling would miss it.

**Results table**, for each process and as an average:

| Metric | Definition |
| --- | --- |
| Turnaround | Finish time - arrival time |
| Waiting | Total time in READY. Not the I/O time |
| Response | First run - arrival time |
| Wake-up delay | Time from READY to RUNNING after an I/O wait. Average and maximum |

Also print the number of context switches (dispatches of a different process than the previous one), the CPU utilization (time with a RUNNING process / total time), and the total time.

CSV header:

```text
mode,quantum_ms,tick_ms,seed,avg_turnaround_ms,avg_waiting_ms,avg_response_ms,editor_delay_avg_ms,editor_delay_max_ms,context_switches,cpu_util_pct,total_ms
```

## 10. Reference results

A prototype gave these results with `sim` mode, 10 ms tick, seed 42, on one CPU core. Your numbers can be a little different, but the **trend** must be the same.

| Quantum | Editor delay, avg / max | Avg waiting | Avg response | Context switches |
| --- | --- | --- | --- | --- |
| 20 ms | 33 / 40 ms | 1349 ms | 13 ms | 232 |
| 100 ms | 145 / 194 ms | 1743 ms | 55 ms | 62 |
| 500 ms | 265 / 764 ms | 2984 ms | 365 ms | 22 |

A larger quantum gives fewer context switches, but the editor becomes slower.

## 11. Acceptance checks

Run all measurements on one core: `taskset -c 0 ./rr_sim ...`. `test.sh` must do checks 1 to 8 automatically, with a `timeout` on each run, and print PASS or FAIL for each check.

1. The build has zero warnings.
2. `sim` mode with quantum 20, 100 and 500 ends by itself with exit code 0, and all 4 processes are TERMINATED.
3. From quantum 20 to 100 to 500, context switches go down and the average editor delay goes up.
4. Two runs with the same seed and quantum give average waiting times within 5% of each other.
5. After a normal exit and after `SIGINT`, no `rr_sim` process, FIFO, or temporary file is left. `SIGINT` gives exit code 130.
6. If the parent is killed with `SIGKILL`, no child stays alive.
7. `live` mode ends correctly when the script writes 9 lines to the FIFO.
8. **Race test:** build a test version with `-DTEST_PREEMPT_DELAY_MS=4` (a sleep just before the preemption `SIGSTOP`) and `-DFILECOPY_BURST_MS=18`. Run it with `--quantum=20`. It must end without a hang. Print how many times the race was handled. The count must be more than 0. The normal build must not contain the delay.
9. Manual check for the video: while the program runs, `ps` shows the states `R` (running), `T` (stopped) and `S` (waiting):

```bash
watch -n 0.2 'ps -o pid,stat,comm --ppid $(pgrep -o rr_sim)'
```

## 12. Suggested order of work

1. `fork()`, stop and continue the children, and clean exit.
2. Timer, ready queue, and RR for the CPU-bound processes.
3. `SIGUSR1`, WAITING state, and the preemption race rule.
4. Metrics, Gantt chart, and CSV.
5. `live` mode.
6. `test.sh`, then `README.md`.

Run the program after each step. At the end, run `make test` and show the real output.
