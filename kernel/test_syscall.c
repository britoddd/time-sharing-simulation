/*
 * test_syscall.c - tests for the system call get_cpu_time
 *
 * Prints PASS or FAIL for each case. Exit code 0 means that all passed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GET_CPU_TIME_NUMBER 548

static bool all_passed = true;

static long get_cpu_time(pid_t pid, uint64_t *utime_ns, uint64_t *stime_ns)
{
	return syscall(GET_CPU_TIME_NUMBER, pid, utime_ns, stime_ns);
}

static void report(bool passed, const char *name, const char *details)
{
	printf("%s  %s (%s)\n", passed ? "PASS" : "FAIL", name, details);
	if (!passed)
		all_passed = false;
}

/* The call must fail with this errno. */
static void expect_error(const char *name, int expected, pid_t pid,
			 uint64_t *utime, uint64_t *stime)
{
	long result;

	errno = 0;
	result = get_cpu_time(pid, utime, stime);
	report(result == -1 && errno == expected, name, strerror(errno));
}

/* The call must succeed, and user + system time must be in this range. */
static void expect_total(const char *name, pid_t pid, double min_ms, double max_ms)
{
	uint64_t utime = 0, stime = 0;
	char details[100];
	double total;

	if (get_cpu_time(pid, &utime, &stime) != 0) {
		report(false, name, strerror(errno));
		return;
	}
	total = (utime + stime) / 1e6;
	snprintf(details, sizeof(details), "user %.0f + system %.0f = %.0f ms",
		 utime / 1e6, stime / 1e6, total);
	report(total >= min_ms && total <= max_ms, name, details);
}

/* Compute until this process used ms milliseconds of CPU in total. */
static void use_cpu_until(int ms)
{
	struct timespec t;

	do {
		for (volatile int i = 0; i < 100000; i++)
			;
		clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
	} while (t.tv_sec * 1000 + t.tv_nsec / 1000000 < ms);
}

static void stop_test(const char *what)
{
	perror(what);
	exit(EXIT_FAILURE);
}

/* The same child is first stopped, then a zombie, then reaped. */
static void test_child(void)
{
	uint64_t utime, stime;
	siginfo_t info;
	int status;
	pid_t pid = fork();

	if (pid < 0)
		stop_test("fork");
	if (pid == 0) {
		use_cpu_until(500);
		raise(SIGSTOP);
		use_cpu_until(700);
		_exit(EXIT_SUCCESS);
	}

	if (waitpid(pid, &status, WUNTRACED) < 0)
		stop_test("waitpid");
	expect_total("6. stopped child, about 500 ms", pid, 450, 550);

	kill(pid, SIGCONT);
	/* WNOWAIT: wait for the exit, but let the child stay a zombie. */
	if (waitid(P_PID, pid, &info, WEXITED | WNOWAIT) < 0)
		stop_test("waitid");
	expect_total("7. zombie child, about 700 ms", pid, 650, 750);

	if (waitpid(pid, &status, 0) < 0)
		stop_test("waitpid");
	expect_error("8. reaped child: ESRCH", ESRCH, pid, &utime, &stime);
}

int main(void)
{
	uint64_t utime, stime;
	/* An address in the kernel. A process must not write there. */
	uint64_t *kernel_address = (uint64_t *)0xffffffff81000000;

	setvbuf(stdout, NULL, _IONBF, 0);	/* the child gets no unprinted text */

	expect_total("1. PID 0, this process", 0, 0, 1000);
	expect_error("2. PID -5: EINVAL", EINVAL, -5, &utime, &stime);
	/* Linux never uses a PID this large. */
	expect_error("3. unknown PID: ESRCH", ESRCH, INT_MAX, &utime, &stime);
	expect_error("4. NULL as utime: EFAULT", EFAULT, 0, NULL, &stime);
	expect_error("4. NULL as stime: EFAULT", EFAULT, 0, &utime, NULL);
	expect_error("5. kernel address: EFAULT", EFAULT, 0, kernel_address, &stime);
	test_child();

	printf("\n%s\n", all_passed ? "All tests passed." : "Some tests FAILED.");
	return all_passed ? EXIT_SUCCESS : EXIT_FAILURE;
}
