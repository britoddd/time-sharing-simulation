# Round Robin time-sharing simulator

One parent process is the scheduler. It creates 4 child processes and shares one CPU between them with Round Robin. A timer (`SIGALRM`) counts the time slice, `SIGSTOP` takes the CPU away, and `SIGCONT` gives it back.

The program needs Linux. It does not run on Windows or macOS.

## Build

```bash
sudo apt install gcc make    # only the first time
make
```

## Run

```bash
taskset -c 0 ./rr_sim                  # time slice of 100 ms
taskset -c 0 ./rr_sim --quantum=20     # shorter time slice
./rr_sim --help                        # all options
```

`taskset -c 0` keeps all processes on one CPU core. The program prints each state change, then a Gantt chart and a results table. A run takes about 5 seconds.

To compare time slices, collect the results in one CSV file:

```bash
for q in 20 100 500; do taskset -c 0 ./rr_sim --quantum=$q --csv=results.csv; done
```

A larger time slice gives fewer context switches, but the editor waits longer for the CPU.

## Live demo

In live mode, `filecopy` writes a real file and `editor` waits for real keyboard input. Use 3 terminals with the same user.

1. Terminal 1, start the simulator:

   ```bash
   taskset -c 0 ./rr_sim --mode=live
   ```

2. Terminal 2, type 9 lines. Each line wakes up the editor:

   ```bash
   cat > /tmp/rr_input
   ```

3. Terminal 3, watch the process states: `R` (running), `T` (stopped), `S` (waiting):

   ```bash
   watch -n 0.2 'ps -o pid,stat,comm --ppid $(pgrep -o rr_sim)'
   ```

The simulator ends after line 9. Press Ctrl+C in terminal 1 to stop it earlier.

## Test

```bash
make test
```

This runs the automatic checks from `REQUIREMENTS.md`, section 11. It takes about 35 seconds.
