/*
 * rr_sim.c - Round Robin time-sharing simulator (Linux)
 *
 * One parent process is the scheduler. It creates child processes with
 * fork() and shares the CPU between them with signals:
 *   SIGCONT lets a child run, SIGSTOP takes the CPU away.
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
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

/* ---------- Scheduler data ---------- */

enum state { NEW, READY, RUNNING, WAITING, TERMINATED };

struct process {
	pid_t pid;
	enum state state;
};

static struct process processes[PROCESS_COUNT];
static pid_t parent_pid;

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

/* ---------- Child process ---------- */

static double clock_ms(clockid_t clock)
{
	struct timespec t;

	clock_gettime(clock, &t);
	return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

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

static void run_child(const struct config *c)
{
	/* If the parent is killed, the kernel kills this child too. */
	if (prctl(PR_SET_PDEATHSIG, SIGKILL) < 0)
		child_die("prctl");
	if (getppid() != parent_pid)	/* the parent died before prctl() */
		_exit(EXIT_FAILURE);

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

int main(void)
{
	parent_pid = getpid();

	for (int i = 0; i < PROCESS_COUNT; i++)
		create_process(i);

	/* No scheduler yet: run the children one after the other. */
	for (int i = 0; i < PROCESS_COUNT; i++) {
		struct process *p = &processes[i];

		printf("%s: continue\n", CONFIG[i].name);
		if (kill(p->pid, SIGCONT) < 0 || waitpid(p->pid, NULL, 0) < 0)
			die("run child");
		p->state = TERMINATED;
		printf("%s: exit\n", CONFIG[i].name);
	}

	cleanup();
	return EXIT_SUCCESS;
}
