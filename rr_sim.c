/*
 * rr_sim.c - Round Robin time-sharing simulator (Linux)
 *
 * One parent process is the scheduler. It creates child processes with
 * fork() and shares the CPU between them with signals:
 *   SIGCONT lets a child run, SIGSTOP takes the CPU away.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------- Workload: change the processes here ---------- */

/* The race test in test.sh builds with a different value. */
#ifndef FILECOPY_BURST_MS
#define FILECOPY_BURST_MS 30
#endif

struct config {
	const char *name;
	int arrival_ms;
	int burst_ms;		/* CPU time of one burst */
	int wait_min_ms;	/* I/O wait after each burst, except the last */
	int wait_max_ms;
	int bursts;
};

static const struct config CONFIG[] = {
	/* name      arrival  burst         wait min, max  bursts */
	{ "compile",       0, 2500,               0,   0,   1 },
	{ "encode",      200, 2000,               0,   0,   1 },
	{ "filecopy",    100, FILECOPY_BURST_MS, 50,  50,   8 },
	{ "editor",      300, 5,                200, 400,  10 },
};

#define PROCESS_COUNT ((int)(sizeof(CONFIG) / sizeof(CONFIG[0])))

/* ---------- Command line options ---------- */

struct options {
	int quantum_ms;
	int tick_ms;
	int seed;
	const char *csv_file;	/* NULL = no CSV output */
};

static struct options options = {
	.quantum_ms = 100,
	.tick_ms = 10,
	.seed = 42,
};

/* ---------- Our own system call (see KERNEL_REQUIREMENTS.md) ---------- */

/* The number of get_cpu_time in the system call table of our kernel. */
#define GET_CPU_TIME_NUMBER 548

static bool has_get_cpu_time;	/* false on a normal kernel */

/* ---------- Scheduler data ---------- */

enum state { NEW, READY, RUNNING, WAITING, TERMINATED };

struct process {
	pid_t pid;
	enum state state;

	/* Measurements. All times are in ms since the start. */
	double ready_since;
	double first_run;	/* -1 = did not run yet */
	double finish;
	double waiting_total;	/* time in READY */
	bool woke_up;		/* became READY after an I/O wait */
	double delay_total;	/* time from wake-up to RUNNING */
	double delay_max;
	int delay_count;

	/* CPU time in ms, reported by our system call. */
	double kernel_user;
	double kernel_system;
};

static struct process processes[PROCESS_COUNT];
static pid_t parent_pid;
static int alive_count = PROCESS_COUNT;

static int running = -1;	/* index of the RUNNING process, -1 = CPU is free */
static int running_ticks;	/* ticks of the current quantum */
static int races_handled;	/* see preempt_running() */
static int context_switches;
static int last_dispatched = -1;
static bool child_failed;	/* then our own exit code is not 0 */
static double start_ms;		/* clock value when the simulation started */

/* The signal handlers only set these flags. The main loop does the work. */
static volatile sig_atomic_t got_sigint;
static volatile sig_atomic_t got_sigusr1;	/* PID of the sender, 0 = none */
static volatile sig_atomic_t got_sigchld;
static volatile sig_atomic_t got_sigalrm;

static sigset_t old_mask;	/* signal mask before we blocked our signals */
static sigset_t wait_mask;	/* mask for sigsuspend(): our signals can arrive */

/* One bar of the Gantt chart. */
struct segment {
	int process;
	double start;
	double end;
};

static struct segment *segments;
static int segment_count;
static int segment_capacity;

/* ---------- Ready queue: a circular FIFO ---------- */

static int queue[PROCESS_COUNT];
static int queue_head;
static int queue_count;

static void queue_push(int i)
{
	queue[(queue_head + queue_count) % PROCESS_COUNT] = i;
	queue_count++;
}

static int queue_pop(void)
{
	int i = queue[queue_head];

	queue_head = (queue_head + 1) % PROCESS_COUNT;
	queue_count--;
	return i;
}

/* ---------- Time and log ---------- */

static double clock_ms(clockid_t clock)
{
	struct timespec t;

	clock_gettime(clock, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static void sleep_ms(int ms)
{
	struct timespec left = { ms / 1000, ms % 1000 * 1000000L };

	/* After an interruption, sleep for the time that is left. */
	while (nanosleep(&left, &left) < 0 && errno == EINTR)
		;
}

/* Milliseconds since the simulation started. */
static double now_ms(void)
{
	return clock_ms(CLOCK_MONOTONIC) - start_ms;
}

static void log_event(double now, const char *event, int i, const char *change)
{
	printf("[%4.0f ms] %-9s %-9s %s\n", now, event, CONFIG[i].name, change);
}

/* ---------- Cleanup and errors ---------- */

/* Leave nothing behind: every exit path of the parent calls this. */
static void cleanup(void)
{
	for (int i = 0; i < PROCESS_COUNT; i++) {
		struct process *p = &processes[i];

		if (p->pid > 0 && p->state != TERMINATED) {
			kill(p->pid, SIGKILL);
			waitpid(p->pid, NULL, 0);
			p->state = TERMINATED;
		}
	}
}

/* Stop the parent after a failed system call. */
static void die(const char *what)
{
	perror(what);
	cleanup();
	exit(EXIT_FAILURE);
}

/* Stop a child after a failed system call. The parent does the cleanup. */
static void child_die(const char *what)
{
	perror(what);
	_exit(EXIT_FAILURE);
}

/* ---------- Signals ---------- */

static void on_sigint(int signo)
{
	(void)signo;
	got_sigint = 1;
}

static void on_sigusr1(int signo, siginfo_t *info, void *context)
{
	(void)signo;
	(void)context;
	got_sigusr1 = info->si_pid;
}

static void on_sigchld(int signo)
{
	(void)signo;
	got_sigchld = 1;
}

static void on_sigalrm(int signo)
{
	(void)signo;
	got_sigalrm = 1;
}

static void install_handler(int signo, void (*handler)(int))
{
	struct sigaction action = { .sa_handler = handler };

	sigemptyset(&action.sa_mask);
	if (sigaction(signo, &action, NULL) < 0)
		die("sigaction");
}

/* SA_SIGINFO gives the handler the PID of the child that sent SIGUSR1. */
static void install_sigusr1_handler(void)
{
	struct sigaction action = {
		.sa_sigaction = on_sigusr1,
		.sa_flags = SA_SIGINFO,
	};

	sigemptyset(&action.sa_mask);
	if (sigaction(SIGUSR1, &action, NULL) < 0)
		die("sigaction");
}

/*
 * Block our signals before fork(). They can then arrive only inside
 * sigsuspend(), so no signal is lost between a flag check and the sleep.
 */
static void setup_signals(void)
{
	sigset_t blocked;

	install_handler(SIGINT, on_sigint);
	install_handler(SIGCHLD, on_sigchld);
	install_handler(SIGALRM, on_sigalrm);
	install_sigusr1_handler();

	sigemptyset(&blocked);
	sigaddset(&blocked, SIGINT);
	sigaddset(&blocked, SIGCHLD);
	sigaddset(&blocked, SIGALRM);
	sigaddset(&blocked, SIGUSR1);
	if (sigprocmask(SIG_BLOCK, &blocked, &old_mask) < 0)
		die("sigprocmask");

	wait_mask = old_mask;
	sigdelset(&wait_mask, SIGINT);
	sigdelset(&wait_mask, SIGCHLD);
	sigdelset(&wait_mask, SIGALRM);
	sigdelset(&wait_mask, SIGUSR1);
}

/* ---------- Child process ---------- */

static bool is_prime(unsigned long n)
{
	for (unsigned long d = 3; d * d <= n; d += 2)
		if (n % d == 0)
			return false;
	return true;
}

/*
 * Do real computation until this process used ms milliseconds of CPU.
 * The CPU clock of the process does not advance while it is stopped.
 */
static void cpu_burst(int ms)
{
	/* volatile: the compiler must not remove the computation */
	static volatile unsigned long primes_found;
	unsigned long number = 1000001;
	double end = clock_ms(CLOCK_PROCESS_CPUTIME_ID) + ms;

	while (clock_ms(CLOCK_PROCESS_CPUTIME_ID) < end) {
		/* Check a group of numbers, so we read the clock less often. */
		for (int i = 0; i < 20; i++, number += 2)
			if (is_prime(number))
				primes_found++;
	}
}

/* The child must not keep the signal setup of the scheduler. */
static void reset_child_signals(void)
{
	signal(SIGCHLD, SIG_DFL);
	signal(SIGALRM, SIG_DFL);
	signal(SIGUSR1, SIG_DFL);
	/* Ctrl+C goes to all processes. Only the parent must react to it. */
	signal(SIGINT, SIG_IGN);
	if (sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0)
		child_die("sigprocmask");
}

/* Simulated I/O: the child sleeps, so it does not need the CPU. */
static void wait_for_io(const struct config *c, unsigned int *seed)
{
	int range = c->wait_max_ms - c->wait_min_ms + 1;

	sleep_ms(c->wait_min_ms + rand_r(seed) % range);
}

static void run_child(int i)
{
	const struct config *c = &CONFIG[i];
	/* Each process has its own seed, so each run has the same waits. */
	unsigned int seed = options.seed + i;

	/* If the parent is killed, the kernel kills this child too. */
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0)
		child_die("prctl");
	if (getppid() != parent_pid)	/* the parent died before prctl() */
		_exit(EXIT_FAILURE);
	reset_child_signals();

	raise(SIGSTOP);		/* wait for the first dispatch */
	cpu_burst(c->burst_ms);
	for (int burst = 1; burst < c->bursts; burst++) {
		if (kill(parent_pid, SIGUSR1) < 0)	/* "I start I/O" */
			child_die("kill SIGUSR1");
		wait_for_io(c, &seed);
		raise(SIGSTOP);		/* "I/O is done", wait for the CPU */
		cpu_burst(c->burst_ms);
	}
	_exit(EXIT_SUCCESS);
}

/* ---------- CPU time from the kernel ---------- */

/* The C library does not know our system call, so we use its number. */
static long get_cpu_time(pid_t pid, uint64_t *utime_ns, uint64_t *stime_ns)
{
	return syscall(GET_CPU_TIME_NUMBER, pid, utime_ns, stime_ns);
}

/* A normal kernel does not have our system call. Then work without it. */
static void detect_get_cpu_time(void)
{
	uint64_t utime, stime;

	if (get_cpu_time(0, &utime, &stime) == 0)
		has_get_cpu_time = true;
	else if (errno == ENOSYS)
		printf("System call get_cpu_time is not available: "
		       "no kernel results.\n");
	else
		die("get_cpu_time");
}

static void read_kernel_time(struct process *p)
{
	uint64_t utime, stime;

	if (!has_get_cpu_time)
		return;
	if (get_cpu_time(p->pid, &utime, &stime) < 0)
		die("get_cpu_time");
	p->kernel_user = utime / 1e6;
	p->kernel_system = stime / 1e6;
}

/* ---------- Create the processes ---------- */

static void create_process(int i)
{
	struct process *p = &processes[i];
	int status;

	p->first_run = -1;

	/* Else the child gets a copy of the text that is not printed yet. */
	fflush(stdout);

	p->pid = fork();
	if (p->pid < 0)
		die("fork");
	if (p->pid == 0)
		run_child(i);

	if (waitpid(p->pid, &status, WUNTRACED) < 0)
		die("waitpid");
	if (!WIFSTOPPED(status)) {
		p->state = TERMINATED;
		fprintf(stderr, "rr_sim: %s did not start\n", CONFIG[i].name);
		cleanup();
		exit(EXIT_FAILURE);
	}
}

/* ---------- State changes ---------- */

static void start_segment(int i, double now)
{
	if (segment_count == segment_capacity) {
		segment_capacity = segment_capacity ? segment_capacity * 2 : 64;
		segments = realloc(segments, segment_capacity * sizeof(*segments));
		if (!segments)
			die("realloc");
	}
	segments[segment_count++] = (struct segment){ i, now, now };
}

/* The running process stops using the CPU. */
static void free_cpu(double now)
{
	segments[segment_count - 1].end = now;
	running = -1;
}

static void make_ready(int i, double now)
{
	processes[i].state = READY;
	processes[i].ready_since = now;
	queue_push(i);
}

static void make_waiting(int i)
{
	double now = now_ms();

	free_cpu(now);
	processes[i].state = WAITING;
	log_event(now, "BLOCK", i, "RUNNING -> WAITING (I/O)");
}

/* status is the value from waitpid(). */
static void terminate(int i, int status)
{
	double now = now_ms();

	if (!WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS) {
		fprintf(stderr, "rr_sim: %s failed\n", CONFIG[i].name);
		child_failed = true;
	}
	if (running == i)
		free_cpu(now);
	processes[i].state = TERMINATED;
	processes[i].finish = now;
	alive_count--;
	log_event(now, "EXIT", i, "RUNNING -> TERMINATED");
}

static void admit_arrivals(void)
{
	double now = now_ms();

	for (int i = 0; i < PROCESS_COUNT; i++) {
		if (processes[i].state == NEW && CONFIG[i].arrival_ms <= now) {
			make_ready(i, now);
			log_event(now, "ARRIVE", i, "NEW -> READY");
		}
	}
}

/* The process leaves the ready queue: how long was it there? */
static void measure_dispatch(struct process *p, double now)
{
	double waited = now - p->ready_since;

	p->waiting_total += waited;
	if (p->first_run < 0)
		p->first_run = now;
	if (p->woke_up) {
		p->woke_up = false;
		p->delay_total += waited;
		p->delay_count++;
		if (waited > p->delay_max)
			p->delay_max = waited;
	}
}

/* If the CPU is free, give it to the head of the ready queue. */
static void dispatch_next(void)
{
	double now = now_ms();
	int i;

	if (running != -1 || queue_count == 0)
		return;

	i = queue_pop();
	running = i;
	running_ticks = 0;
	if (last_dispatched != -1 && last_dispatched != i)
		context_switches++;
	last_dispatched = i;

	measure_dispatch(&processes[i], now);
	processes[i].state = RUNNING;
	start_segment(i, now);
	log_event(now, "DISPATCH", i, "READY -> RUNNING");
	if (kill(processes[i].pid, SIGCONT) < 0)
		die("kill SIGCONT");
}

/*
 * Take a SIGUSR1 that already arrived but is still blocked.
 * Returns true if there was one.
 */
static bool take_pending_sigusr1(void)
{
	const struct timespec no_wait = { 0, 0 };
	sigset_t set;

	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	return sigtimedwait(&set, NULL, &no_wait) == SIGUSR1;
}

static int find_process(pid_t pid)
{
	for (int i = 0; i < PROCESS_COUNT; i++)
		if (processes[i].pid == pid)
			return i;
	return -1;
}

/*
 * Like waitpid(), but read the CPU time of a child that exited first.
 * After waitpid() reaps the child, its PID does not exist any more.
 */
static pid_t wait_for_child(idtype_t type, pid_t pid, int *status, int flags)
{
	siginfo_t info;
	int i;

	/* WNOWAIT: only look at the event, do not reap the child. */
	info.si_pid = 0;	/* stays 0 if there is no event */
	if (waitid(type, pid, &info, WEXITED | WSTOPPED | WNOWAIT | flags) < 0)
		return -1;
	if (info.si_pid == 0)
		return 0;

	i = find_process(info.si_pid);
	if (i != -1 && info.si_code != CLD_STOPPED)
		read_kernel_time(&processes[i]);

	return waitpid(info.si_pid, status, WUNTRACED | flags);
}

/*
 * Take the CPU away from the running process.
 *
 * Race: the process can send SIGUSR1 ("I start I/O") at the same moment.
 * It must then become WAITING and not READY, or the simulation can hang.
 * So we first stop it. After that it cannot send a new signal, and the
 * check for a SIGUSR1 gives a final answer.
 */
static void preempt_running(void)
{
	int i = running;
	pid_t pid = processes[i].pid;
	int status;
	double now;

#ifdef TEST_PREEMPT_DELAY_MS
	sleep_ms(TEST_PREEMPT_DELAY_MS);	/* only in the race test */
#endif
	if (kill(pid, SIGSTOP) < 0)
		die("kill SIGSTOP");
	if (wait_for_child(P_PID, pid, &status, 0) < 0)
		die("wait for child");

	/* The process can exit just before SIGSTOP reaches it. */
	if (!WIFSTOPPED(status)) {
		terminate(i, status);
		return;
	}

	if (take_pending_sigusr1()) {
		races_handled++;
		make_waiting(i);
		/* Our SIGSTOP also stopped its I/O. Let the I/O continue. */
		if (kill(pid, SIGCONT) < 0)
			die("kill SIGCONT");
		return;
	}

	now = now_ms();
	free_cpu(now);
	make_ready(i, now);
	log_event(now, "PREEMPT", i, "RUNNING -> READY (quantum ended)");
}

/* ---------- Main loop: react to the signals ---------- */

static void handle_sigint(void)
{
	cleanup();
	printf("\nInterrupted: all child processes are stopped.\n");
	exit(128 + SIGINT);
}

static void handle_sigusr1(pid_t pid)
{
	int i = find_process(pid);

	if (i != -1 && i == running)
		make_waiting(i);
}

/* A child stopped itself, because its I/O is done. */
static void handle_io_done(int i)
{
	double now;

	/* Very short I/O: its SIGUSR1 came after we checked the flags. */
	if (i == running) {
		take_pending_sigusr1();
		make_waiting(i);
	}

	if (processes[i].state == WAITING) {
		now = now_ms();
		make_ready(i, now);
		processes[i].woke_up = true;
		log_event(now, "IO-DONE", i, "WAITING -> READY");
	}
}

static void handle_sigchld(void)
{
	pid_t pid;
	int status;

	/* Signals can merge: one SIGCHLD can stand for many children. */
	while ((pid = wait_for_child(P_ALL, 0, &status, WNOHANG)) > 0) {
		int i = find_process(pid);

		if (i == -1)
			continue;
		if (WIFSTOPPED(status))
			handle_io_done(i);
		else
			terminate(i, status);
	}
	if (pid < 0 && errno != ECHILD)
		die("wait for child");
}

static void handle_tick(void)
{
	admit_arrivals();

	if (running == -1)
		return;
	running_ticks++;
	if (running_ticks * options.tick_ms < options.quantum_ms)
		return;

	if (queue_count == 0)
		running_ticks = 0;	/* nobody waits: start a new quantum */
	else
		preempt_running();
}

static void start_timer(void)
{
	struct itimerval timer;

	timer.it_interval.tv_sec = options.tick_ms / 1000;
	timer.it_interval.tv_usec = options.tick_ms % 1000 * 1000;
	timer.it_value = timer.it_interval;
	if (setitimer(ITIMER_REAL, &timer, NULL) < 0)
		die("setitimer");
}

static void run_scheduler(void)
{
	admit_arrivals();
	dispatch_next();

	while (alive_count > 0) {
		/* Sleep until a signal comes. No busy waiting. */
		sigsuspend(&wait_mask);

		if (got_sigint)
			handle_sigint();
		if (got_sigusr1) {
			pid_t pid = got_sigusr1;

			got_sigusr1 = 0;
			handle_sigusr1(pid);
		}
		if (got_sigchld) {
			got_sigchld = 0;
			handle_sigchld();
		}
		if (got_sigalrm) {
			got_sigalrm = 0;
			handle_tick();
		}
		dispatch_next();
	}
}

/* ---------- Results ---------- */

struct summary {
	double turnaround;	/* averages over all processes */
	double waiting;
	double response;
	double cpu_util_pct;
	double total;
};

static double average_delay(const struct process *p)
{
	return p->delay_count ? p->delay_total / p->delay_count : 0;
}

static struct summary summarize(double total)
{
	struct summary s = { .total = total };
	double busy = 0;

	for (int i = 0; i < PROCESS_COUNT; i++) {
		const struct process *p = &processes[i];

		s.turnaround += (p->finish - CONFIG[i].arrival_ms) / PROCESS_COUNT;
		s.waiting += p->waiting_total / PROCESS_COUNT;
		s.response += (p->first_run - CONFIG[i].arrival_ms) / PROCESS_COUNT;
	}
	for (int i = 0; i < segment_count; i++)
		busy += segments[i].end - segments[i].start;
	s.cpu_util_pct = 100 * busy / total;
	return s;
}

/* Print "| name start-end " and begin a new line after about 100 characters. */
static void print_bar(const char *name, double start, double end)
{
	static int column;
	char text[64];
	int length = snprintf(text, sizeof(text), "| %s %.0f-%.0f ",
			      name, start, end);

	if (column + length > 100) {
		printf("|\n");
		column = 0;
	}
	printf("%s", text);
	column += length;
}

static void print_gantt(void)
{
	double previous_end = 0;

	printf("\nGantt chart (ms):\n");
	for (int i = 0; i < segment_count; i++) {
		const struct segment *s = &segments[i];

		/* A dispatch needs some microseconds. That is not idle time. */
		if (s->start - previous_end >= 1)
			print_bar("idle", previous_end, s->start);
		print_bar(CONFIG[s->process].name, s->start, s->end);
		previous_end = s->end;
	}
	printf("|\n");
}

static void print_results(const struct summary *s)
{
	double delay_total = 0;
	double delay_max = 0;
	int delay_count = 0;

	printf("\nResults (ms):\n");
	printf("%-10s %10s %10s %10s %14s %14s\n", "Process", "Turnaround",
	       "Waiting", "Response", "Wake-up avg", "Wake-up max");
	for (int i = 0; i < PROCESS_COUNT; i++) {
		const struct process *p = &processes[i];

		printf("%-10s %10.0f %10.0f %10.0f", CONFIG[i].name,
		       p->finish - CONFIG[i].arrival_ms, p->waiting_total,
		       p->first_run - CONFIG[i].arrival_ms);
		if (p->delay_count > 0)
			printf(" %14.0f %14.0f\n", average_delay(p), p->delay_max);
		else
			printf(" %14s %14s\n", "-", "-");

		delay_total += p->delay_total;
		delay_count += p->delay_count;
		if (p->delay_max > delay_max)
			delay_max = p->delay_max;
	}
	printf("%-10s %10.0f %10.0f %10.0f %14.0f %14.0f\n", "Average",
	       s->turnaround, s->waiting, s->response,
	       delay_count ? delay_total / delay_count : 0, delay_max);

	printf("\nContext switches:         %d\n", context_switches);
	printf("CPU utilization:          %.1f %%\n", s->cpu_util_pct);
	printf("Total time:               %.0f ms\n", s->total);
	printf("Preemption races handled: %d\n", races_handled);
}

/* Total time that process i was RUNNING, measured by the simulator. */
static double running_time(int i)
{
	double total = 0;

	for (int s = 0; s < segment_count; s++)
		if (segments[s].process == i)
			total += segments[s].end - segments[s].start;
	return total;
}

/* Compare the CPU time from the kernel with our own measurement. */
static void print_kernel_results(void)
{
	double sum = 0;

	for (int i = 0; i < PROCESS_COUNT; i++)
		sum += processes[i].kernel_user + processes[i].kernel_system;

	printf("\nCPU time from the kernel, system call %d (ms):\n",
	       GET_CPU_TIME_NUMBER);
	printf("%-10s %12s %14s %13s %18s %10s\n", "Process", "Kernel user",
	       "Kernel system", "Kernel total", "Simulator running",
	       "CPU share");
	for (int i = 0; i < PROCESS_COUNT; i++) {
		const struct process *p = &processes[i];
		double total = p->kernel_user + p->kernel_system;

		printf("%-10s %12.0f %14.0f %13.0f %18.0f %8.1f %%\n",
		       CONFIG[i].name, p->kernel_user, p->kernel_system, total,
		       running_time(i), sum > 0 ? 100 * total / sum : 0);
	}
}

static const struct process *find_editor(void)
{
	for (int i = 0; i < PROCESS_COUNT; i++)
		if (strcmp(CONFIG[i].name, "editor") == 0)
			return &processes[i];
	return &processes[0];
}

/* Append one line, so that many runs can be compared in one file. */
static void write_csv(const struct summary *s)
{
	const struct process *editor = find_editor();
	FILE *file = fopen(options.csv_file, "a");

	if (!file || fseek(file, 0, SEEK_END) < 0)
		die(options.csv_file);
	if (ftell(file) == 0)
		fprintf(file, "quantum_ms,tick_ms,seed,avg_turnaround_ms,"
			"avg_waiting_ms,avg_response_ms,editor_delay_avg_ms,"
			"editor_delay_max_ms,context_switches,cpu_util_pct,"
			"total_ms\n");
	fprintf(file, "%d,%d,%d,%.1f,%.1f,%.1f,%.1f,%.1f,%d,%.1f,%.1f\n",
		options.quantum_ms, options.tick_ms, options.seed,
		s->turnaround, s->waiting, s->response,
		average_delay(editor), editor->delay_max,
		context_switches, s->cpu_util_pct, s->total);
	if (fclose(file) != 0)
		die(options.csv_file);
}

/* ---------- Command line ---------- */

static void print_usage(FILE *out)
{
	fprintf(out,
		"Usage: ./rr_sim [options]\n"
		"  --quantum=MS     time slice, a multiple of the tick (default 100)\n"
		"  --tick=MS        timer period (default 10)\n"
		"  --seed=N         seed for the random waits (default 42)\n"
		"  --csv=FILE       append one result line to FILE\n"
		"  --help           print this text\n");
}

/* Exit code 2 means: wrong command line. */
static void usage_error(const char *message)
{
	fprintf(stderr, "rr_sim: %s\n", message);
	print_usage(stderr);
	exit(2);
}

static int parse_number(const char *text, int min, const char *message)
{
	char *end;
	long value;

	errno = 0;
	value = strtol(text, &end, 10);
	if (errno != 0 || end == text || *end != '\0' || value < min || value > 1000000)
		usage_error(message);
	return (int)value;
}

static void parse_options(int argc, char **argv)
{
	static const struct option LONG_OPTIONS[] = {
		{ "quantum", required_argument, NULL, 'q' },
		{ "tick",    required_argument, NULL, 't' },
		{ "seed",    required_argument, NULL, 's' },
		{ "csv",     required_argument, NULL, 'c' },
		{ "help",    no_argument,       NULL, 'h' },
		{ NULL, 0, NULL, 0 }
	};
	int option;

	while ((option = getopt_long(argc, argv, "", LONG_OPTIONS, NULL)) != -1) {
		switch (option) {
		case 'q':
			options.quantum_ms = parse_number(optarg, 1,
				"--quantum must be a number from 1 to 1000000");
			break;
		case 't':
			options.tick_ms = parse_number(optarg, 1,
				"--tick must be a number from 1 to 1000000");
			break;
		case 's':
			options.seed = parse_number(optarg, 0,
				"--seed must be a number from 0 to 1000000");
			break;
		case 'c':
			options.csv_file = optarg;
			break;
		case 'h':
			print_usage(stdout);
			exit(EXIT_SUCCESS);
		default:
			usage_error("bad option");
		}
	}
	if (optind < argc)
		usage_error("unexpected argument");
	if (options.quantum_ms % options.tick_ms != 0)
		usage_error("--quantum must be a multiple of --tick");
}

int main(int argc, char **argv)
{
	struct summary summary;

	parse_options(argc, argv);
	setvbuf(stdout, NULL, _IOLBF, 0);	/* show each log line at once */
	parent_pid = getpid();
	setup_signals();
	detect_get_cpu_time();

	for (int i = 0; i < PROCESS_COUNT; i++)
		create_process(i);

	/* The clock starts only when all children exist and are stopped. */
	start_ms = clock_ms(CLOCK_MONOTONIC);
	start_timer();
	run_scheduler();

	summary = summarize(now_ms());
	print_gantt();
	print_results(&summary);
	if (has_get_cpu_time)
		print_kernel_results();
	if (options.csv_file)
		write_csv(&summary);

	cleanup();
	free(segments);
	return child_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
