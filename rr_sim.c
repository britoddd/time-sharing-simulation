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
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------- Workload: change the processes here ---------- */

struct config {
	const char *name;
	int arrival_ms;
	int burst_ms;
};

static const struct config CONFIG[] = {
	/* name       arrival  burst */
	{ "compile",        0,  2500 },
	{ "encode",       200,  2000 },
};

#define PROCESS_COUNT ((int)(sizeof(CONFIG) / sizeof(CONFIG[0])))

/* ---------- Command line options ---------- */

struct options {
	int quantum_ms;
	int tick_ms;
};

static struct options options = {
	.quantum_ms = 100,
	.tick_ms = 10,
};

/* ---------- Scheduler data ---------- */

enum state { NEW, READY, RUNNING, WAITING, TERMINATED };

struct process {
	pid_t pid;
	enum state state;
};

static struct process processes[PROCESS_COUNT];
static pid_t parent_pid;
static int alive_count = PROCESS_COUNT;

static int running = -1;	/* index of the RUNNING process, -1 = CPU is free */
static int running_ticks;	/* ticks of the current quantum */
static double start_ms;		/* clock value when the simulation started */

/* The signal handlers only set these flags. The main loop does the work. */
static volatile sig_atomic_t got_sigint;
static volatile sig_atomic_t got_sigchld;
static volatile sig_atomic_t got_sigalrm;

static sigset_t old_mask;	/* signal mask before we blocked our signals */
static sigset_t wait_mask;	/* mask for sigsuspend(): our signals can arrive */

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
	/* Ctrl+C goes to all processes. Only the parent must react to it. */
	signal(SIGINT, SIG_IGN);
	if (sigprocmask(SIG_SETMASK, &old_mask, NULL) < 0)
		child_die("sigprocmask");
}

static void run_child(const struct config *c)
{
	/* If the parent is killed, the kernel kills this child too. */
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0)
		child_die("prctl");
	if (getppid() != parent_pid)	/* the parent died before prctl() */
		_exit(EXIT_FAILURE);
	reset_child_signals();

	raise(SIGSTOP);		/* wait for the first dispatch */
	cpu_burst(c->burst_ms);
	_exit(EXIT_SUCCESS);
}

/* ---------- Create the processes ---------- */

static void create_process(int i)
{
	struct process *p = &processes[i];
	int status;

	/* Else the child gets a copy of the text that is not printed yet. */
	fflush(stdout);

	p->pid = fork();
	if (p->pid < 0)
		die("fork");
	if (p->pid == 0)
		run_child(&CONFIG[i]);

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

static void make_ready(int i)
{
	processes[i].state = READY;
	queue_push(i);
}

static void terminate(int i, double now)
{
	if (running == i)
		running = -1;
	processes[i].state = TERMINATED;
	alive_count--;
	log_event(now, "EXIT", i, "RUNNING -> TERMINATED");
}

static void admit_arrivals(void)
{
	double now = now_ms();

	for (int i = 0; i < PROCESS_COUNT; i++) {
		if (processes[i].state == NEW && CONFIG[i].arrival_ms <= now) {
			make_ready(i);
			log_event(now, "ARRIVE", i, "NEW -> READY");
		}
	}
}

/* If the CPU is free, give it to the head of the ready queue. */
static void dispatch_next(void)
{
	if (running != -1 || queue_count == 0)
		return;

	running = queue_pop();
	running_ticks = 0;
	processes[running].state = RUNNING;
	log_event(now_ms(), "DISPATCH", running, "READY -> RUNNING");
	if (kill(processes[running].pid, SIGCONT) < 0)
		die("kill SIGCONT");
}

/* Take the CPU away from the running process. */
static void preempt_running(void)
{
	int i = running;
	pid_t pid = processes[i].pid;
	int status;

	if (kill(pid, SIGSTOP) < 0)
		die("kill SIGSTOP");
	if (waitpid(pid, &status, WUNTRACED) < 0)
		die("waitpid");

	/* The process can exit just before SIGSTOP reaches it. */
	if (!WIFSTOPPED(status)) {
		terminate(i, now_ms());
		return;
	}

	running = -1;
	make_ready(i);
	log_event(now_ms(), "PREEMPT", i, "RUNNING -> READY (quantum ended)");
}

/* ---------- Main loop: react to the signals ---------- */

static void handle_sigint(void)
{
	cleanup();
	printf("\nInterrupted: all child processes are stopped.\n");
	exit(128 + SIGINT);
}

static int find_process(pid_t pid)
{
	for (int i = 0; i < PROCESS_COUNT; i++)
		if (processes[i].pid == pid)
			return i;
	return -1;
}

static void handle_sigchld(void)
{
	pid_t pid;
	int status;

	/* Signals can merge: one SIGCHLD can stand for many children. */
	while ((pid = waitpid(-1, &status, WNOHANG | WUNTRACED)) > 0) {
		int i = find_process(pid);

		if (i != -1 && !WIFSTOPPED(status))
			terminate(i, now_ms());
	}
	if (pid < 0 && errno != ECHILD)
		die("waitpid");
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

/* ---------- Command line ---------- */

static void print_usage(FILE *out)
{
	fprintf(out,
		"Usage: ./rr_sim [options]\n"
		"  --quantum=MS     time slice, a multiple of the tick (default 100)\n"
		"  --tick=MS        timer period (default 10)\n"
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
	parse_options(argc, argv);
	setvbuf(stdout, NULL, _IOLBF, 0);	/* show each log line at once */
	parent_pid = getpid();
	setup_signals();

	for (int i = 0; i < PROCESS_COUNT; i++)
		create_process(i);

	/* The clock starts only when all children exist and are stopped. */
	start_ms = clock_ms(CLOCK_MONOTONIC);
	start_timer();
	run_scheduler();

	cleanup();
	return EXIT_SUCCESS;
}
