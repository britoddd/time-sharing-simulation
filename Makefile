CC = gcc
CFLAGS = -std=c11 -Wall -Wextra -O2

all: rr_sim

rr_sim: rr_sim.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f rr_sim

.PHONY: all clean
