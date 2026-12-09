#!/bin/sh
# Build and run the host tests without make.
#
# Git Bash on Windows ships no make, so this exists so that the tests can
# still be run there. The Makefile is the primary entry point; this mirrors
# it and must be kept in step.
set -u
CC=${CC:-cc}
CFLAGS=${CFLAGS:--std=gnu11 -Wall -Wextra -O1 -g}
COMMON=../common/include
JUNC=../junction/main
CAR=../car/main

cd "$(dirname "$0")" || exit 1
fail=0

build_and_run() {
  name=$1; shift
  printf "\n=== %s ===\n" "$name"
  # shellcheck disable=SC2086
  if ! $CC $CFLAGS "$@" -o "$name" ; then
    echo "$name: BUILD FAILED"; fail=1; return
  fi
  ./"$name" || fail=1
}

build_and_run test_lights_fsm    -I. -I$JUNC -I$COMMON test_lights_fsm.c    $JUNC/lights_fsm.c
build_and_run test_predict_model -I. -I$CAR  -I$COMMON test_predict_model.c $CAR/predict_model.c
build_and_run test_timing        -I. -Istub  -I$COMMON test_timing.c        ../common/timing.c

echo
if [ "$fail" -eq 0 ]; then echo "ALL SUITES PASSED"; else echo "SUITE FAILURES"; fi
exit "$fail"
