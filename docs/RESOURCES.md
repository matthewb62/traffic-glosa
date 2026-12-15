# Resources and timing evidence

The numbers behind the slides' resource summary and timing evidence, and how
to reproduce them. Priorities, cores, periods and stack sizes are copied from
each board's `config.h` and are final. **Cells marked TBC need a capture from
the real boards** (section 4 says how); fill them in and keep the raw lines in
section 5.

---

## 1. Tasks

`Stack` is what we allocate (`config.h`, bytes). `Free` is the lowest the
free stack has ever been (`stack_free` in `rt`, from
`uxTaskGetStackHighWaterMark`). `CPU` is the task's share of total run time
across both cores (`cpu` in `rt`), so 50% means one whole core.

### Junction

| Task | Prio | Core | Period / trigger | Stack (B) | Free, min (B) | CPU, load off | CPU, load on |
|---|---|---|---|---|---|---|---|
| `lights` | 10 | 1 | 10 ms, `xTaskDelayUntil` | 3072 | TBC | TBC | TBC |
| `pedestrian` | 8 | 1 | Button ISR → notification | 2048 | TBC | TBC | TBC |
| `comms_rx` | 5 | 0 | UART bytes | 4096 | TBC | TBC | TBC |
| `comms_tx` | 5 | 0 | `status_q` | 4096 | TBC | TBC | TBC |
| `comms_hb` | 5 | 0 | 1 s | 4096 | TBC | TBC | TBC |
| `espnow_tx` | 4 | 0 | 200 ms | 3072 | TBC | TBC | TBC |
| `mqtt` | 3 | 0 | Notification | 3072 | TBC | TBC | TBC |
| `rtstats` | 2 | 0 | 100 ms wake, `stats` 1 s | 4096 | TBC | TBC | TBC |
| `load` | 1 | 1 | Spins while `load on` | 1024 | TBC | ≈0 | TBC (expect ≈50) |
| `IDLE1` | 0 | 1 | — | IDF | — | TBC | TBC (expect ≈0) |

### Car

| Task | Prio | Core | Period / trigger | Stack (B) | Free, min (B) | CPU |
|---|---|---|---|---|---|---|
| `sensor` | 10 | 1 | 10 ms, `xTaskDelayUntil` | 3072 | TBC | TBC |
| `predict` | 6 | 1 | `event_q`, or 200 ms | 3072 | TBC | TBC |
| `indicator` | 5 | 1 | 100 ms | 2048 | TBC | TBC |
| `reset_btn` | 5 | 1 | Button ISR → notification | 2048 | TBC | TBC |
| `comms_rx` / `comms_tx` / `comms_hb` | 5 | 0 | As junction | 4096 each | TBC | TBC |
| `mqtt` | 3 | 0 | Notification | 3072 | TBC | TBC |
| `rtstats` | 2 | 0 | As junction | 4096 | TBC | TBC |

Tasks the IDF creates (WiFi at priority 23, `esp_timer`, `ipc0/1`, `tiT`,
esp-mqtt, the idle tasks) appear in `rt` too. Leave them in the raw capture,
and on the slide show only ours plus `IDLE1`.

### Queues

| Board | Queue | Depth | Item | Producer → consumer |
|---|---|---|---|---|
| Both | `cmd_q` | 8 | `cmd_msg_t` | `comms_rx` / `mqtt` → control task |
| Both | `status_q` | 16 | `status_msg_t` | control / `rtstats` → `comms_tx` |
| Car | `event_q` | 16 | `light_event_t` | `sensor` → `predict` |

## 2. Flash and RAM (`idf.py size`)

| | Junction | Car |
|---|---|---|
| Flash, code (`.text`) | TBC | TBC |
| Flash, read-only data (`.rodata`) | TBC | TBC |
| Total image size | TBC | TBC |
| DRAM used (`.data` + `.bss`) | TBC | TBC |
| IRAM used | TBC | TBC |
| Free heap at run time (`heap` in `hb`) | TBC | TBC |

The largest static RAM user of our own is the MQTT outbox: 64 lines × 256 B
≈ 16.5 KB per board, a fixed size so a long outage cannot grow it.

## 3. Timing evidence

From the `stats` line (period of the 10 ms loop, measured with
`esp_timer_get_time()`). A **miss** is a period over 11 000 µs.

| Condition | Board | min µs | avg µs | max µs | exec max µs | misses | drops |
|---|---|---|---|---|---|---|---|
| Normal running | Junction | TBC | TBC | TBC | TBC | TBC | TBC |
| `load on` | Junction | TBC | TBC | TBC | TBC | TBC | TBC |
| WiFi dropped and reconnecting | Junction | TBC | TBC | TBC | TBC | TBC | TBC |
| Host unplugged, then replugged | Junction | TBC | TBC | TBC | TBC | TBC | TBC |
| Normal running | Car | TBC | TBC | TBC | TBC | TBC | TBC |

**The argument for the slide.** The loop's worst execution time (`exec max`)
against its 10 ms period is the margin. If, say, it is 40 µs, the control
task uses 0.4% of core 1, so nothing short of a higher-priority task on the
same core could make it miss. That is why the priority-1 hog changes nothing,
and why moving everything with a radio to core 0 matters: the WiFi task
(priority 23) is the only thing on the chip that would outrank it.

## 4. How to capture

Do it all in one session, with `server.py --record` running so the session
can also be replayed as a backup demo.

```powershell
python host\server.py --junction COM5 --car COM4 --record capture.jsonl
```

1. **Size.** On a machine with ESP-IDF v6.1, in each of `junction\` and
   `car\`, run `idf.py build` and then `idf.py size`. Paste both summaries into
   section 5.
2. **Normal running.** Start the junction and let it run at least two full
   cycles (80 s). On the dashboard's Engineering tab press **Stats**, and copy
   the junction's `stats` line from the Log. Press **Task stats** for `rt`.
   Do the same on the car.
3. **Load on.** Press **Load** (on). Wait 30 s. Copy a `stats` line and an
   `rt` line. While it runs, watch the board's serial log for `task_wdt`
   lines mentioning `IDLE1`. The hog starves core 1's idle task, so the task
   watchdog may complain. Note whether it does; it is expected, not a fault
   in the control loop. Press **Load** (off).
4. **WiFi drop** (only if WiFi is set up). Switch the phone hotspot off for
   about 30 s, then on again. Copy a `stats` line from during the outage and
   one from after reconnecting.
5. **Host disconnect.** The USB cable also powers the board, so pulling it
   resets the board rather than testing a disconnect. Instead stop the
   dashboard (Ctrl+C in its terminal) for 20 s, so nothing is reading the
   port, then start it again. The lights must keep cycling throughout. Copy
   the next `stats` line: `drops` may have risen, `misses` must not.
6. Fill in sections 1–3 from the copied lines.

`lamp_test` and `pin_dump` reset the counters, so don't run either during a
capture, or start the capture again after.

## 5. Raw captures

Paste the lines exactly as received, so anyone can check the tables against
them.

```
idf.py size, junction:

idf.py size, car:

stats, junction, normal:

rt, junction, normal:

stats, junction, load on:

rt, junction, load on:

stats, junction, WiFi down:

stats, junction, after reconnect:

stats, car, normal:

rt, car, normal:
```
