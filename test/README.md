# Host unit tests

Tests for the three pure-logic modules, built and run on a laptop with
nothing but a C compiler. **No ESP-IDF environment needed.**

```sh
cd test
make              # build and run everything
./run_tests.sh    # same, for machines with no make (e.g. Git Bash)
```

Both print a per-suite summary and exit non-zero if anything failed.

## Why these three modules

`lights_fsm.c`, `predict_model.c` and `timing.c` deliberately contain no
FreeRTOS, no GPIO and no clock of their own. That is not accidental tidiness:
it is what makes the awkward cases testable at all. A 30-second green, a
button press landing in the same tick as a phase change, a junction whose
timing changes mid-run, a dropped sensor reading, or a period of exactly
11000 microseconds are all either slow or impossible to reproduce on the
bench, and all trivial here.

| Suite | Module | Covers |
| --- | --- | --- |
| `test_lights_fsm` | `junction/main/lights_fsm.c` | DESIGN.md section 5: phase order for 2/3/4 approaches, phase durations and cycle lengths, only ever one green, the crossing sequence and latch, repeat presses, stop/start, `set_timing` bounds and next-green semantics, rush mode, command validation, and a property test of `fsm_green_in_ms()` (the ESP-NOW payload) |
| `test_predict_model` | `car/main/predict_model.c` | DESIGN.md section 6: 20 s and 40 s cycles, lamp colour including inferred amber, jitter, mid-run timing changes both ways, a missed edge, green-sensor-only, the never-green case, reset, stale estimates, the pedestrian-crossing limitation, and replay of a CSV fake log |
| `test_timing` | `common/timing.c` | DESIGN.md section 10: period min/avg/max, the histogram, the miss threshold, execution time, drops, the load label, and that a diagnostic reset discards the gap it caused |

## Tests that exist because they caught something

Worth knowing, because these are the ones to point at if asked whether the
tests earn their keep:

- **`test_cycle_40s`** caught a timestamp of `0` being used as the "no green
  seen yet" sentinel, which silently threw away the first cycle.
- **`test_missed_edge`** caught a single dropped sensor reading being treated
  as a timing change, which doubled the cycle estimate. A dropped reading and
  a genuine doubling look identical from one interval, so the model now gives
  the benefit of the doubt exactly once.
- **`test_miss_threshold`** caught the deadline counter using `>=` when
  DESIGN.md defines a miss as a period `> 11 ms`, so a period of exactly
  11000 microseconds -- the last acceptable one -- was counted as a failure.
- **`test_load_label`** caught `lamp_test` clearing the counters with
  `timing_init()`, which also wiped the `load` flag. A capture taken after a
  lamp test with the hog running claimed `load:false`, and a timing capture
  that does not say whether the hog was running proves nothing.

## Fixtures

`fixtures/cycle_40s.csv` is a fake log in the format DESIGN.md section 6
specifies (`t_ms,lamp,state`). It matters beyond convenience: a capture taken
off the real hardware can be replayed through the model on a laptop, so a
prediction that misbehaved on the bench can be debugged without the bench.

`stub/esp_timer.h` is a host stand-in for the one IDF function `timing.c`
needs. The test drives that clock by hand, which is how a 4.8 s diagnostic
gap becomes an assertion instead of something you hope to catch on a scope.
