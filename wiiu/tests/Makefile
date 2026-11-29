# Host tests for the portable recorder state machine; no Wii U toolchain needed.
CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror
INCLUDE := -I../plugin/source

.PHONY: all check clean
all: check

test_recorder_state: test_recorder_state.c ../plugin/source/recorder_state.c ../plugin/source/recorder_state.h
	$(CC) $(CFLAGS) $(INCLUDE) -o $@ test_recorder_state.c ../plugin/source/recorder_state.c

check: test_recorder_state
	./test_recorder_state

clean:
	rm -f test_recorder_state
