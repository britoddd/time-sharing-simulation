CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -O2

all: rr_sim

rr_sim: rr_sim.c
	$(CC) $(CFLAGS) -o $@ $<

# Tests for our system call. They pass only on the -rr kernel.
test_syscall: kernel/test_syscall.c
	$(CC) $(CFLAGS) -o $@ $<

test: all
	bash test.sh

clean:
	rm -f rr_sim rr_sim_race test_syscall

.PHONY: all clean test
