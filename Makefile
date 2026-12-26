CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -O2

all: rr_sim

rr_sim: rr_sim.c
	$(CC) $(CFLAGS) -o $@ $<

test: all
	bash test.sh

clean:
	rm -f rr_sim rr_sim_race

.PHONY: all clean test
