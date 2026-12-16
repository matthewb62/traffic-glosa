# Resources and timing evidence

The numbers behind the slides' resource summary and timing evidence, and how
to reproduce them. Priorities, cores, periods and stack sizes are copied from
each board's `config.h`. The measured numbers were captured from the real
boards on 16 Dec 2026 (section 4 says how); the raw lines every number comes
from are copied, exactly as the boards sent them, into section 5.

---

## 1. Tasks

`Stack` is what we allocate (`config.h`, bytes). `Free` is the lowest the
free stack has ever been (`stack_free` in `rt`, from the stack high-water
mark), taken over both `rt` captures. `CPU` is the task's share of **one
core's** time since boot (`cpu` in `rt`), which is why `IDLE0` and `IDLE1`
each read close to 100%.

### Junction

| Task | Prio | Core | Period / trigger | Stack (B) | Free, min (B) | CPU, load off | CPU, load on |
|---|---|---|---|---|---|---|---|
| `lights` | 10 | 1 | 10 ms, `xTaskDelayUntil` | 3072 | 2348 | 0.5% | 0.5% |
| `pedestrian` | 8 | 1 | Button ISR → notification | 2048 | 1532 | 0.0% | 0.0% |
| `comms_rx` | 5 | 0 | UART bytes | 4096 | 3128 | 0.0% | 0.0% |
| `comms_tx` | 5 | 0 | `status_q` | 4096 | 2056 | 0.2% | 0.2% |
| `comms_hb` | 5 | 0 | 1 s | 4096 | 2248 | 0.0% | 0.0% |
| `espnow_tx` | 4 | 0 | 200 ms | 3072 | 1944 | 0.2% | 0.2% |
| `mqtt` | 3 | 0 | Notification | 3072 | 1472 | 0.5% | 0.5% |
| `rtstats` | 2 | 0 | 100 ms wake, `stats` 1 s | 4096 | 2664 | 0.0% | 0.0% |
| `load` | 1 | 1 | Spins while `load on` | 1024 | 508 | 0.0% | ≈99%* |
| `IDLE1` | 0 | 1 | — | IDF | 1028 | 99.4% | ≈0%* |

\* `rt` reports CPU since boot, so the load-on figures are worked out from
the two `rt` lines either side of the test: across the 48.5 s between them
`load` ran for 39.6 s and `IDLE1` for 8.6 s, and the hog was on for about
40 s of that window. While it is on it takes all of core 1 that `lights` and
`pedestrian` do not need, and `lights` stays at 0.5%.

### Car

| Task | Prio | Core | Period / trigger | Stack (B) | Free, min (B) | CPU |
|---|---|---|---|---|---|---|
| `sensor` | 10 | 1 | 10 ms, `xTaskDelayUntil` | 3072 | 2292 | 1.0% |
| `predict` | 6 | 1 | `event_q`, or 200 ms | 3072 | 2436 | 0.0% |
| `indicator` | 5 | 1 | 100 ms | 2048 | 1532 | 0.0% |
| `reset_btn` | 5 | 1 | Button ISR → notification | 2048 | 1532 | 0.0% |
| `comms_rx` / `comms_tx` / `comms_hb` | 5 | 0 | As junction | 4096 each | 3208 / 2056 / 2328 | 0.0 / 0.5 / 0.0% |
| `mqtt` | 3 | 0 | Notification | 3072 | 1476 | 0.9% |
| `rtstats` | 2 | 0 | As junction | 4096 | 2616 | 0.0% |
| `IDLE1` | 0 | 1 | — | IDF | 916 | 98.8% |

Tasks the IDF creates appear in `rt` too: `wifi` (23), `esp_timer` (22),
`sys_evt` (20), `tiT` (lwIP, 18), esp-mqtt's `mqtt_task` (3), `ipc0`/`ipc1`,
`Tmr Svc` and the idle tasks. **Every one of them is on core 0 except
`ipc1` and `IDLE1`**: `tiT` and `Tmr Svc` are unpinned by default and are
pinned to core 0 in `sdkconfig.defaults` (see section 3). On the slide show
only ours plus `IDLE1`.

### Queues

| Board | Queue | Depth | Item | Producer → consumer |
|---|---|---|---|---|
| Both | `cmd_q` | 8 | `cmd_msg_t` | `comms_rx` / `mqtt` → control task |
| Both | `status_q` | 16 | `status_msg_t` | control / `rtstats` → `comms_tx` |
| Car | `event_q` | 16 | `light_event_t` | `sensor` → `predict` |

## 2. Flash and RAM (`idf.py size`)

Built with ESP-IDF **v5.3.6** (the laptop the boards were flashed from); a
v6.1 build will differ by a few KB.

| | Junction | Car |
|---|---|---|
| Flash, code (`.text`) | 678 838 B | 678 998 B |
| Flash, read-only data (`.rodata`) | 136 788 B | 136 292 B |
| Total image size | 938 816 B (45% of the 2 MB flash) | 938 228 B |
| DRAM used (`.data` + `.bss`) | 62 956 B of 180 736 (34.8%) | 63 052 B (34.9%) |
| IRAM used | 105 282 B of 131 072 (80.3%) | 105 026 B (80.1%) |
| Free heap at run time (`heap` in `hb`) | ≈156 KB | ≈152 KB |

The largest static RAM users of our own are the MQTT outbox (64 lines ×
256 B ≈ 16.5 KB per board, a fixed size so a long outage cannot grow it) and
the `rt` buffers (about 8 KB, static so they are not on any task's stack).

## 3. Timing evidence

From the `stats` line (period of the 10 ms loop, measured with
`esp_timer_get_time()`). A **miss** is a period over 11 000 µs. The counters
run from boot, so each row includes everything before it.

| Condition | Board | min µs | avg µs | max µs | exec max µs | misses | drops |
|---|---|---|---|---|---|---|---|
| Boot, WiFi + MQTT connect, 257 s running | Junction | 9303 | 9999 | 10 652 | 413 | 0 | 0 |
| + 40 s `load on` | Junction | 9303 | 9999 | 10 652 | 413 | 0 | 0 |
| + 38 s hotspot outage, then reconnect | Junction | 9303 | 9999 | 10 652 | 413 | 0 | 0 |
| + host stopped 20 s, then restarted | Junction | 9303 | 9999 | 10 652 | 413 | 0 | 0 |
| Boot, WiFi + MQTT connect, 169 s running | Car | 9321 | 9999 | 10 682 | 799 | 0 | 0 |
| + hotspot outage, host stop (322 s in all) | Car | 9321 | 9999 | 10 682 | 799 | 0 | 0 |

Nothing moved through the WiFi outage or the host stop: the boards kept
cycling, WiFi came back as soon as the hotspot did and MQTT a second later,
and neither board reset when the dashboard reopened its port. By the end,
45 915 junction periods had been measured and 45 913 were within ±100 µs of
10 ms. To the end of the load test the histogram (`hist`, bounds 9000 / 9900 / 10 000 /
10 100 / 10 500 / 11 000 / 20 000 µs) was `[0, 1, 1201, 29412, 0, 1, 0, 0]`.

**The argument for the slide.** The loop's worst execution time is 413 µs
against its 10 ms period, so the control task uses 0.5% of core 1. Only
something of higher priority on the same core could make it miss, and the
only such things left on core 1 are `ipc1` and interrupts. That is why the
priority-1 hog changes nothing.

**What it took to get there** (worth telling in the interview; each was found
from these numbers):

1. **Flash writes.** Writing flash disables the flash cache on *both* cores,
   so it freezes core 1 too. WiFi saved its config to NVS on every connect
   and the PHY saved calibration data at boot; we saw misses around boot and
   WiFi connects. Both are now off (`sdkconfig.defaults`), and the worst
   execution time fell from ~1.3 ms to ~0.4 ms.
2. **The task watchdog.** The load hog starves `IDLE1`, so the watchdog fired
   every 5 s, and its handler stalls core 1 for ~30 ms to print a backtrace:
   exactly one miss per report. The watchdog no longer watches `IDLE1` on the
   junction (it still watches `IDLE0`); core 1's deadlines are watched by
   `misses` instead.
3. **lwIP on the real-time core.** `rt` showed `tiT`, lwIP's priority-18
   task, unpinned (`core: -1`), so it could preempt `lights` whenever a
   packet arrived: ~250 periods were 0.5–1.3 ms late, and one missed. Pinned
   to core 0; the late periods went from ~250 to 1.

## 4. How to capture

Do it all in one session, with `server.py --record` running so the session
can also be replayed as a backup demo.

```powershell
python host\server.py --junction COM5 --car COM4 --mqtt --record host\data\capture.jsonl
```

1. **Size.** In each of `junction\` and `car\`, run `idf.py build` and then
   `idf.py size`. Paste both summaries into section 5.
2. **Normal running.** Start the junction and let it run at least two full
   cycles (80 s). On the dashboard's Engineering tab press **Stats**, and copy
   the junction's `stats` line from the Log. Press **Task stats** for `rt`.
   Do the same on the car.
3. **Load on.** Press **Load** (on). Wait 30 s. Copy a `stats` line and an
   `rt` line, then press **Load** (off). There should be no `task_wdt` lines
   in the log (section 3, point 2).
4. **WiFi drop** (only if WiFi is set up). Switch the phone hotspot off for
   about 30 s, then on again. Copy a `stats` line from during the outage and
   one from after reconnecting.
5. **Host disconnect.** The USB cable also powers the board, so pulling it
   resets the board rather than testing a disconnect. Instead stop the
   dashboard (Ctrl+C in its terminal) for 20 s, so nothing is reading the
   port, then start it again (with a different `--record` file, or the
   first one is overwritten). The board's `ms` should carry on, not restart. The lights must keep cycling throughout. Copy
   the next `stats` line: `drops` may have risen, `misses` must not.
6. Fill in sections 1–3 from the copied lines.

`lamp_test` and `pin_dump` reset the counters, so don't run either during a
capture, or start the capture again after.

## 5. Raw captures

The lines exactly as received.

```
idf.py size, junction (IDF v5.3.6):
  Flash Code .text 678838 | .rodata 136788 | IRAM 105282 (80.32%)
  DRAM 62956 (34.83%): .bss 45304, .data 17652
  Total image size: 938816 bytes

idf.py size, car (IDF v5.3.6):
  Flash Code .text 678998 | .rodata 136292 | IRAM 105026 (80.13%)
  DRAM 63052 (34.89%): .bss 45400, .data 17652
  Total image size: 938228 bytes

stats, junction, normal (from boot):
{"t":"stats","dev":"junction","seq":1031,"ms":257321,"period_us":{"min":9303,"avg":9999,"max":10652},"exec_us":{"max":413},"misses":0,"drops":0,"load":false,"hist":[0,1,972,24741,0,1,0,0]}

rt, junction, normal:
{"t":"rt","dev":"junction","seq":1,"ms":254125,"tasks":[{"name":"rtstats","prio":2,"core":0,"cpu":0.0,"stack_free":3432},{"name":"IDLE1","prio":0,"core":1,"cpu":99.4,"stack_free":1028},{"name":"IDLE0","prio":0,"core":0,"cpu":94.4,"stack_free":920},{"name":"tiT","prio":18,"core":0,"cpu":0.9,"stack_free":1932},{"name":"load","prio":1,"core":1,"cpu":0.0,"stack_free":508},{"name":"espnow_tx","prio":4,"core":0,"cpu":0.2,"stack_free":1944},{"name":"comms_hb","prio":5,"core":0,"cpu":0.0,"stack_free":2248},{"name":"mqtt","prio":3,"core":0,"cpu":0.5,"stack_free":1472},{"name":"mqtt_task","prio":3,"core":0,"cpu":0.2,"stack_free":3880},{"name":"lights","prio":10,"core":1,"cpu":0.5,"stack_free":2348},{"name":"pedestrian","prio":8,"core":1,"cpu":0.0,"stack_free":1532},{"name":"ipc0","prio":1,"core":0,"cpu":0.0,"stack_free":400},{"name":"ipc1","prio":24,"core":1,"cpu":0.0,"stack_free":496},{"name":"sys_evt","prio":20,"core":0,"cpu":0.0,"stack_free":528},{"name":"comms_rx","prio":5,"core":0,"cpu":0.0,"stack_free":3240},{"name":"comms_tx","prio":5,"core":0,"cpu":0.2,"stack_free":2056},{"name":"wifi","prio":23,"core":0,"cpu":2.6,"stack_free":3500},{"name":"esp_timer","prio":22,"core":0,"cpu":0.2,"stack_free":3232},{"name":"Tmr Svc","prio":1,"core":0,"cpu":0.0,"stack_free":1508}]}

stats, junction, load on:
{"t":"stats","dev":"junction","seq":1229,"ms":306321,"period_us":{"min":9303,"avg":9999,"max":10652},"exec_us":{"max":413},"misses":0,"drops":0,"load":true,"hist":[0,1,1201,29412,0,1,0,0]}

rt, junction, load on:
{"t":"rt","dev":"junction","seq":2,"ms":302626,"tasks":[{"name":"rtstats","prio":2,"core":0,"cpu":0.0,"stack_free":2664},{"name":"load","prio":1,"core":1,"cpu":13.1,"stack_free":508},{"name":"IDLE0","prio":0,"core":0,"cpu":94.4,"stack_free":920},{"name":"IDLE1","prio":0,"core":1,"cpu":86.3,"stack_free":1028},{"name":"tiT","prio":18,"core":0,"cpu":0.9,"stack_free":1932},{"name":"espnow_tx","prio":4,"core":0,"cpu":0.2,"stack_free":1944},{"name":"mqtt","prio":3,"core":0,"cpu":0.5,"stack_free":1472},{"name":"comms_hb","prio":5,"core":0,"cpu":0.0,"stack_free":2248},{"name":"mqtt_task","prio":3,"core":0,"cpu":0.2,"stack_free":3880},{"name":"lights","prio":10,"core":1,"cpu":0.5,"stack_free":2348},{"name":"ipc0","prio":1,"core":0,"cpu":0.0,"stack_free":400},{"name":"ipc1","prio":24,"core":1,"cpu":0.0,"stack_free":496},{"name":"sys_evt","prio":20,"core":0,"cpu":0.0,"stack_free":528},{"name":"esp_timer","prio":22,"core":0,"cpu":0.2,"stack_free":3232},{"name":"wifi","prio":23,"core":0,"cpu":2.6,"stack_free":3500},{"name":"comms_rx","prio":5,"core":0,"cpu":0.0,"stack_free":3128},{"name":"comms_tx","prio":5,"core":0,"cpu":0.2,"stack_free":2056},{"name":"Tmr Svc","prio":1,"core":0,"cpu":0.0,"stack_free":1508},{"name":"pedestrian","prio":8,"core":1,"cpu":0.0,"stack_free":1532}]}

stats, junction, WiFi down (hotspot off at ms 359420):
{"t":"stats","dev":"junction","seq":1506,"ms":375321,"period_us":{"min":9303,"avg":9999,"max":10652},"exec_us":{"max":413},"misses":0,"drops":0,"load":false,"hist":[0,1,1408,36105,0,1,0,0]}

stats, junction, after reconnect (MQTT back at ms 398420):
{"t":"stats","dev":"junction","seq":1622,"ms":404321,"period_us":{"min":9303,"avg":9999,"max":10652},"exec_us":{"max":413},"misses":0,"drops":0,"load":false,"hist":[0,1,1464,38949,0,1,0,0]}

stats, junction, after the host was stopped for 20 s:
{"t":"stats","dev":"junction","seq":1842,"ms":459321,"period_us":{"min":9303,"avg":9999,"max":10652},"exec_us":{"max":413},"misses":0,"drops":0,"load":false,"hist":[0,1,1704,44209,0,1,0,0]}

stats, car, after the outage and the host stop:
{"t":"stats","dev":"car","seq":2257,"ms":322213,"period_us":{"min":9321,"avg":9999,"max":10682},"exec_us":{"max":799},"misses":0,"drops":0,"load":false,"hist":[0,1,1901,30314,0,1,0,0]}

stats, car, normal (from boot):
{"t":"stats","dev":"car","seq":1186,"ms":169213,"period_us":{"min":9321,"avg":9999,"max":10682},"exec_us":{"max":799},"misses":0,"drops":0,"load":false,"hist":[0,1,970,15945,0,1,0,0]}

rt, car, normal:
{"t":"rt","dev":"car","seq":2,"ms":165717,"tasks":[{"name":"rtstats","prio":2,"core":0,"cpu":0.0,"stack_free":2616},{"name":"IDLE1","prio":0,"core":1,"cpu":98.8,"stack_free":916},{"name":"IDLE0","prio":0,"core":0,"cpu":92.5,"stack_free":920},{"name":"tiT","prio":18,"core":0,"cpu":1.5,"stack_free":1920},{"name":"indicator","prio":5,"core":1,"cpu":0.0,"stack_free":1532},{"name":"predict","prio":6,"core":1,"cpu":0.0,"stack_free":2436},{"name":"mqtt","prio":3,"core":0,"cpu":0.9,"stack_free":1476},{"name":"comms_hb","prio":5,"core":0,"cpu":0.0,"stack_free":2328},{"name":"mqtt_task","prio":3,"core":0,"cpu":0.2,"stack_free":3800},{"name":"sensor","prio":10,"core":1,"cpu":1.0,"stack_free":2292},{"name":"ipc0","prio":1,"core":0,"cpu":0.0,"stack_free":400},{"name":"ipc1","prio":24,"core":1,"cpu":0.0,"stack_free":496},{"name":"sys_evt","prio":20,"core":0,"cpu":0.0,"stack_free":500},{"name":"comms_rx","prio":5,"core":0,"cpu":0.0,"stack_free":3208},{"name":"comms_tx","prio":5,"core":0,"cpu":0.5,"stack_free":2056},{"name":"wifi","prio":23,"core":0,"cpu":3.5,"stack_free":3456},{"name":"esp_timer","prio":22,"core":0,"cpu":0.2,"stack_free":3152},{"name":"Tmr Svc","prio":1,"core":0,"cpu":0.0,"stack_free":1508},{"name":"reset_btn","prio":5,"core":1,"cpu":0.0,"stack_free":1532}]}
```
