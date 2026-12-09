# Host unit tests for the pure-logic modules.
#
# These build with nothing but a C compiler and make -- no ESP-IDF
# environment needed -- which is the whole reason lights_fsm.c,
# predict_model.c and timing.c contain no FreeRTOS, no GPIO and no clock of
# their own. Any of the three of us can run them on any machine.
#
#   make           build and run everything
#   make build     build only
#   make clean
#
# On a machine with no make, use ./run_tests.sh instead.

CC      ?= cc
CFLAGS  ?= -std=gnu11 -Wall -Wextra -O1 -g

COMMON  := ../common/include
JUNC    := ../junction/main
CAR     := ../car/main

TESTS   := test_lights_fsm test_predict_model test_timing

.DEFAULT_GOAL := test
.PHONY: test build clean

build: $(TESTS)

# Each suite is its own binary, so one crashing cannot hide the others, and
# the exit status says which one failed.
test: build
	@fail=0; \
	for t in $(TESTS); do \
	  echo; echo "=== $$t ==="; \
	  ./$$t || fail=1; \
	done; \
	echo; \
	if [ $$fail -eq 0 ]; then echo "ALL SUITES PASSED"; else echo "SUITE FAILURES"; fi; \
	exit $$fail

test_lights_fsm: test_lights_fsm.c test_util.h $(JUNC)/lights_fsm.c $(JUNC)/lights_fsm.h
	$(CC) $(CFLAGS) -I. -I$(JUNC) -I$(COMMON) -o $@ test_lights_fsm.c $(JUNC)/lights_fsm.c

test_predict_model: test_predict_model.c test_util.h $(CAR)/predict_model.c $(CAR)/predict_model.h
	$(CC) $(CFLAGS) -I. -I$(CAR) -I$(COMMON) -o $@ test_predict_model.c $(CAR)/predict_model.c

# -Istub supplies a host esp_timer.h; the test drives the clock itself.
test_timing: test_timing.c test_util.h ../common/timing.c $(COMMON)/timing.h
	$(CC) $(CFLAGS) -I. -Istub -I$(COMMON) -o $@ test_timing.c ../common/timing.c

clean:
	rm -f $(TESTS) $(addsuffix .exe,$(TESTS)) run_*.exe
