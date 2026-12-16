# Code walkthrough

How the code is put together, module by module: which task runs it, at what
priority and on which core, and why; how data moves between tasks; and the
questions we expect in the interview, with answers. All three of us should be
able to give any answer in here.

`docs/DESIGN.md` is the source of truth for every number. Where this document
gives a priority or a period, it is copied from the board's `config.h`.

---

## 1. The system in one picture

```
                         USB serial (JSON lines)                MQTT (same JSON)
   laptop: server.py  <-------------------------->  both boards  ------------> course broker
   + browser dashboard                                                         cs4447/glosa/...

   JUNCTION ESP32                                    CAR ESP32
   ------------------------------------------        ------------------------------------------
   core 1 (real time)                                core 1 (real time)
     lights      prio 10  every 10 ms                  sensor     prio 10  every 10 ms
     pedestrian  prio 8   button ISR                   predict    prio 6   event_q / 200 ms
     load        prio 1   test hog                     indicator  prio 5   every 100 ms
                                                       reset_btn  prio 5   button ISR
   core 0 (comms)                                    core 0 (comms)
     comms rx/tx/hb prio 5                             comms rx/tx/hb prio 5
     espnow_tx   prio 4   every 200 ms  ---ESP-NOW-->  (rx callback on the WiFi task)
     mqtt        prio 3                                mqtt       prio 3
     rtstats     prio 2   every 1 s                    rtstats    prio 2

   14 LEDs, buzzer, button                           2 LDRs on ADC1, 2 LEDs, buzzer, button
```

The car's two LDRs sit beside the junction's **South** red and green lamps,
inside light-blocking tubes. The car never talks to the junction to learn the
cycle; it watches the lamps. ESP-NOW ("connected mode") is the optional extra.

## 2. The rules every module follows

From `CLAUDE.md` and DESIGN.md section 10. Most interview questions about
"why did you do X" come back to one of these.

1. **Pins only in `pins.h`; priorities, cores, stacks, periods only in
   `config.h`.** `main.c` reads them and creates every task, so each board's
   whole schedule is on one screen. Shared modules in `common/` take a
   `task_cfg_t` instead of knowing their own priority.
2. **ISRs only notify.** `IRAM_ATTR`, one `vTaskNotifyGiveFromISR()`, nothing
   else. All work is deferred to a task.
3. **Periodic tasks use `xTaskDelayUntil()`**, so the period is fixed to a
   grid and does not drift with execution time.
4. **Control tasks never block.** Queues are read and written with timeout 0;
   a full queue is a counted drop, never a wait.
5. **No logging in the timed path.** The 10 ms loops record numbers; the
   priority-2 stats task formats and sends them.
6. **Nothing writes flash at run time.** A flash write turns the flash cache
   off on *both* cores, which freezes core 1 too. Our code never writes
   flash, and `sdkconfig.defaults` turns off the IDF's two writers (WiFi
   saving its config to NVS, PHY saving calibration data).
7. **The network is never fatal.** No `ESP_ERROR_CHECK()` on the WiFi, MQTT or
   ESP-NOW path. A radio that will not start means running without a radio,
   not rebooting the traffic lights.

## 3. Junction board

### Tasks

| Task | Prio | Core | Stack (B) | Trigger | Why this priority |
|---|---|---|---|---|---|
| `lights` | 10 | 1 | 3072 | `xTaskDelayUntil` 10 ms | Safety-critical. A late tick is a wrong lamp. Highest of ours. |
| `pedestrian` | 8 | 1 | 2048 | Notification from the button ISR | Must feel instant to a person (~100 ms) but a late lamp is worse, so below `lights` |
| `comms_rx`, `comms_tx`, `comms_hb` | 5 | 0 | 4096 each | UART bytes / `status_q` / 1 s | Host link. A late status line costs nothing |
| `espnow_tx` | 4 | 0 | 3072 | 200 ms (5 Hz) | Connected mode is a nice-to-have |
| `mqtt` | 3 | 0 | 3072 | Task notification | Slow, bursty network that is allowed to stall for seconds |
| `rtstats` | 2 | 0 | 4096 | 100 ms wake, `stats` every 1 s | Pure reporting. Should lose to everything |
| `load` | 1 | 1 | 1024 | Spins while `load on` | Test hog. Pinned to core 1 on purpose: it must compete with `lights` to prove anything |

Plus tasks we do not create: `wifi` (23), `esp_timer` (22), `sys_evt` (20),
lwIP's `tiT` (18), esp-mqtt's `mqtt_task` (3), `Tmr Svc`, `ipc0`/`ipc1` and
the two idle tasks. Every one of them is on core 0 except `ipc1` and `IDLE1`.
`tiT`, `Tmr Svc` and `mqtt_task` are unpinned by default; `sdkconfig.defaults`
pins all three to core 0, so nothing we did not put on core 1 can run there.

### Modules

| File | What it does |
|---|---|
| `main.c` | Creates `cmd_q` (8) and `status_q` (16), then starts every task with values from `config.h`. Start order is commented at the top. |
| `lights.c` | **The control task.** Each tick: take a crossing request, drain `cmd_q` (timeout 0) and ack each command, `fsm_tick(10)`, drive 14 lamp GPIOs and the buzzer, hand the phase to `espnow_tx`, toggle the IO2 probe, push `state` on change or every 500 ms. Also the `lamp_test` and `pin_dump` diagnostics. |
| `lights_fsm.c` | **Pure logic, no FreeRTOS.** The N→E→S→W sequence, amber, all-red, the pedestrian latch, rush mode, `set_timing`. Driven only by `fsm_tick(ms)`, which is why it can be unit-tested on a laptop. |
| `pedestrian.c` | Button ISR → notification → 50 ms debounce → `lights_request_crossing()`. |
| `buzzer_pattern.c` | Beep every 500 ms during pedestrian green, worked out from the FSM state inside the control tick. Uses `common/buzzer.c` (LEDC PWM at 2 kHz). |
| `espnow_tx.c` | Broadcasts `espnow_phase_t` at 5 Hz when broadcast is on. Gets the phase from `lights` through a one-deep mailbox. |
| `load.c` | Priority-1 CPU hog for the real-time test. |
| `pins.h`, `config.h` | Every pin; every number. |

## 4. Car board

### Tasks

| Task | Prio | Core | Stack (B) | Trigger | Why this priority |
|---|---|---|---|---|---|
| `sensor` | 10 | 1 | 3072 | `xTaskDelayUntil` 10 ms | Real-time data acquisition. A late sample is a lost edge, and a lost edge corrupts the learned cycle |
| `predict` | 6 | 1 | 3072 | `event_q`, or 200 ms timeout | Must keep up with the sensor, but the sensor must never wait for it, so lower and fed by a queue |
| `indicator` | 5 | 1 | 2048 | 100 ms | Human-visible output; 100 ms is imperceptible |
| `reset_btn` | 5 | 1 | 2048 | Notification from the button ISR | "Respond to the human" work, same tier as the indicator |
| `comms_rx/tx/hb` | 5 | 0 | 4096 each | As junction | Host link |
| `mqtt` | 3 | 0 | 3072 | As junction | Network |
| `rtstats` | 2 | 0 | 4096 | As junction | Reporting |

There is no ESP-NOW task on the car: packets arrive in a callback on the WiFi
task (core 0), which copies them into a slot and returns.

### Modules

| File | What it does |
|---|---|
| `main.c` | Creates `event_q` (16), `cmd_q` (8), `status_q` (16); starts every task. The data path is drawn in its header comment. |
| `sensor.c` | Reads both LDRs on ADC1 every 10 ms. **Self-calibrating threshold:** tracks each channel's min and max, threshold at the midpoint, 10% hysteresis, 50 ms debounce, slow decay so a stray torch does not widen the span forever. Pushes one `light_event_t` per confirmed edge onto `event_q`, timestamped where the edge started. |
| `predict_model.c` | **Pure logic.** Cycle length = time between consecutive green-on edges, smoothed with an EWMA (¼ weight). Re-seeds if a cycle differs by more than 30% (the junction's timing was changed). Time to green = cycle − time since last green. Confidence is 0 until 2 cycles, then rises with cycles seen and falls with variance. |
| `predict.c` | Wraps the model in a task. Owns the model, the car's command handling and the 200 ms `pred` message. Prefers a fresh ESP-NOW broadcast for the countdown, but keeps learning either way. |
| `indicator.c` | Red LED while stopped at red; green LED blinks faster as green approaches (800 ms down to 150 ms), solid on green; buzzer beeps in the last 3 s. Polls `predict_get()`. |
| `espnow_rx.c` | Receive callback: check length and version, copy 27 bytes into a mutex-protected slot, stamp the time. |
| `reset_button.c` | Same ISR pattern as the junction's pedestrian button; clears the learned model. |

## 5. Shared code (`common/`)

| File | What it does |
|---|---|
| `protocol.h` / `protocol.c` | Every type that crosses a module, board or process boundary. Encoding is hand-rolled `snprintf` (no heap on the transmit path); decoding uses cJSON (incoming text is the one thing we do not control). |
| `comms.c` | UART0 at 115200. `rx` assembles lines into commands on `cmd_q`; `tx` turns `status_q` into JSON lines; `hb` sends a heartbeat every 1 s. Every line sent is also handed to MQTT. |
| `mqtt_link.c` | WiFi bring-up (STA mode even with no credentials, because ESP-NOW needs the driver), a 64-line outbox (oldest dropped), the `mqtt` task, reconnect with backoff 1→30 s. Commands from the broker go through the same `comms_submit_cmd()` as serial. |
| `timing.c` | The timing evidence: period min/avg/max, 8-bucket histogram, misses (period > 11 ms), worst execution time, drops. Lock-free: only the measured loop writes the timing fields. |
| `rtstats.c` | The reporting task: `stats` every 1 s, `rt` (CPU % and stack high-water per task) on request, and the `pin_dump` diagnostic. |
| `buzzer.c` | LEDC PWM init and on/off, shared because both boards wire a buzzer the same way. |
| `task_cfg.h` | `{prio, core, stack}`, so shared modules hold no scheduling numbers of their own. |

## 6. How data moves between tasks

### Queues (spec requirement 3)

| Queue | Depth | Producer → consumer | Direction | Blocking |
|---|---|---|---|---|
| `cmd_q` | 8 | `comms_rx` (or `mqtt`) → `lights` / `predict` | Host → control | Producer timeout 0 (acks `busy` if full); consumer timeout 0 every tick |
| `status_q` | 16 | `lights` / `predict` / `rtstats` → `comms_tx` | Control → host | Producers timeout 0, drop counted; consumer blocks forever |
| `event_q` (car) | 16 | `sensor` → `predict` | One way | Producer timeout 0, drop counted; consumer blocks with a timeout that doubles as the 200 ms `pred` cadence |

`cmd_q` in and `status_q` out is the **bi-directional exchange**: a command goes
in, and its `ack` (with the same `id`) and the resulting `state` come back out.

### The other hand-offs, and why each is the mechanism it is

| Hand-off | Mechanism | Why |
|---|---|---|
| Button ISR → handler task | Task notification (`vTaskNotifyGiveFromISR`) | Cheapest `FromISR` primitive: one write to the task's notification word, no queue storage |
| `pedestrian` → `lights` | `volatile bool` flag, read and cleared each tick | One bit of information; the FSM ignores repeat presses anyway, so a press that lands between the read and the clear costs nothing |
| `lights` → `espnow_tx` | One-deep mailbox: `xQueueOverwrite` / `xQueuePeek` | Writer is the priority-10 control task and must **never** wait. Overwrite on a length-1 queue cannot block or fail |
| `predict` → `indicator` | Mutex around a 3-field copy, 10 ms timeout | Neither side has a hard deadline. Priority inheritance bounds the wait; the timeout turns the worst case into one skipped update |
| ESP-NOW callback → `predict` | Mutex around a 27-byte slot | Same reasoning: no deadlines on either side |
| Control tasks → `rtstats` | `volatile bool` request flags | "Please send `rt` / `stats` / `pin_dump`". A request twice before servicing should still produce one report |
| Loop → `timing` counters | Lock-free, single writer | A lock would let the stats task make the control loop wait |
| `comms_tx` + `rtstats` → UART0 | Mutex, 200 ms timeout | Two low-priority writers; neither is on a timed path |
| Any task → MQTT outbox | Spinlock for one `memcpy` | Keeps `mqtt_link_publish()` non-blocking for its callers |

## 7. ISR design

```
button falling edge
  -> GPIO ISR (IRAM_ATTR): vTaskNotifyGiveFromISR(), portYIELD_FROM_ISR()   ~10 instructions
  -> handler task (junction prio 8 / car prio 5, core 1): ulTaskNotifyTake()
       vTaskDelay(50 ms)            debounce -- the thing an ISR can never do
       gpio_get_level() == 0 ?      still pressed: a real press, not a spike
       lights_request_crossing()    (car: predict_reset_model())
       ulTaskNotifyTake(pdTRUE, 0)  swallow the notifications the bounce left
```

- **Which core runs the ISR:** core 0. The GPIO ISR service is allocated on
  the core that calls `gpio_install_isr_service()`, and that call happens in
  `app_main`, which runs on core 0. So a button press never interrupts the
  10 ms loop on core 1. The handler *task* is pinned to core 1.
- **Record, clear, signal:** the IDF's GPIO ISR service reads and clears the
  interrupt status and calls our handler, which only signals the task.
  `portYIELD_FROM_ISR()` switches straight to that task when the ISR returns
  if it outranks whatever was running, instead of waiting for the next tick.
- **Why `IRAM_ATTR`:** the handler (and the service, via `ESP_INTR_FLAG_IRAM`)
  lives in internal RAM, so it can still run while a flash write has the
  flash cache switched off, and it never waits on a cache miss.
- **Ten presses, one crossing:** the task drains the notifications the bounce
  left, and the FSM ignores a press while a crossing is already waiting.
- **IO34** (junction button) is input-only with no internal pull-up, hence the
  10 kΩ on the breadboard. **IO27** (car button) has one, so no resistor.

## 8. Timing evidence (spec requirement 7)

We use software timing rather than a logic analyser, and say so.

- `timing_tick_begin()` at the top of each 10 ms iteration reads
  `esp_timer_get_time()` (1 µs resolution) and records the period since the
  last one: min, average, max, an 8-bucket histogram centred on 10 000 µs, and
  a **miss** whenever a period exceeds 11 000 µs.
- `timing_tick_end()` records the worst **execution time** of the loop body.
- `rtstats` sends it all as a `stats` line every second; the dashboard's
  Timing card draws it.
- `load on` starts a priority-1 hog on core 1. `stats` must not change and
  `rt` shows the hog taking the core's spare time.
- `lamp_test` and `pin_dump` reset the counters afterwards, so the evidence
  only ever describes normal running.
- IO2 toggles every tick, so a scope would show a 50 Hz square wave.

What we measured on the boards (16 Dec): **0 misses on both boards**
through boot, WiFi connect, 40 s of `load on`, a 38 s hotspot outage and a
20 s host stop. Junction loop: worst period 10 652 µs, worst execution 413 µs
of 10 000. Car loop: 10 682 µs and 799 µs. `docs/RESOURCES.md` has the full
numbers, how to reproduce them, and the three causes of misses we found and
fixed on the way (flash writes, the watchdog under load, unpinned lwIP).

## 9. Protocol in brief

Newline-delimited JSON on UART0 at 115200, also published to MQTT. Every
protocol line starts with `{`; every other line is log output and the host
ignores it. Every message has `t`, `dev`, `seq`, `ms`. Every command has an
`id` and gets exactly one `ack` with that `id`, including bad and unknown ones.
Heartbeat every 1 s; the host calls a board disconnected after 3 s of silence.
Full table: DESIGN.md section 7.

| Message | From | When |
|---|---|---|
| `state` | junction | On change and every 500 ms |
| `pred` | car | Every 200 ms |
| `hb` | both | Every 1 s |
| `stats` | both | Every 1 s and on request |
| `rt` | both | On request |
| `ack` | both | Once per command |
| `cmd` | host | `start`, `stop`, `set_timing`, `set_approaches`, `mode`, `broadcast`, `load`, `stats`, `rt`, `reset_model`, `lamp_test`, `pin_dump` |

ESP-NOW (junction → car) is a packed, versioned binary struct,
`espnow_phase_t`: the served approach, its colour, time remaining, and time
to green for all four approaches.

## 10. Host side (`host/`)

| File | What it does |
|---|---|
| `server.py` | FastAPI + uvicorn. Opens both serial ports, reconnects on unplug, ignores non-`{` lines, fans messages out to browsers over one WebSocket, forwards commands back. `--demo` (fake boards), `--record` / `--replay` (backup demo), `--mqtt` (record history from the broker). |
| `glosa_proto.py` | Line framing and parsing, shared by the server and the console so they cannot disagree. |
| `fake_device.py` | Software junction and car that run the same state machine and model as the firmware, so `--demo` behaves like the hardware. |
| `mqtt_bridge.py`, `history.py` | Subscribe to the boards' MQTT topics and store every message in SQLite; compute the History tab's graphs. |
| `console.py` | Bench tool: readable serial monitor with single-key commands. |
| `static/` | The single-page dashboard: Junction map, Engineering (timing, resources, controls, log), History. No CDN or build step, because the interview room may be offline. |
| `test_history.py`, `test/` | Host tests: the history maths, and the three pure-logic firmware modules (`lights_fsm`, `predict_model`, `timing`) built with plain `cc`. |

---

## 11. Questions we expect, with answers

**Why these priorities?**
Ordered by the cost of being late. A late lamp tick is a safety fault (10).
A late crossing response is noticeable to a person (8). A late status line,
broadcast packet or MQTT message costs nothing anyone would notice (5, 4, 3).
Statistics are worth the least (2). The load hog is at 1 so that the test
shows a lower-priority task cannot disturb control. The gaps leave room to
insert a task without renumbering.

**Why pin to cores?**
The WiFi task runs at priority 23, above anything we create, and a reconnect
storm can keep it busy for a long time. On a single core it would preempt the
control loop. With the control loop on core 1 and everything with a radio on
core 0 (including esp-mqtt's task, via `sdkconfig.defaults`), the WiFi stack
cannot preempt the lights at all. That is the spec's stretch goal.
We learned the hard way that "everything" has to include the IDF's own tasks:
lwIP's `tiT` (priority 18) is unpinned by default, `rt` showed it as core
-1, and the histogram had ~250 periods 0.5 to 1.3 ms late. Pinning it to core
0 took that to 1.

**Why `xTaskDelayUntil` and not `vTaskDelay`?**
`vTaskDelay(10)` waits 10 ms *after the body finishes*, so the period is
10 ms plus execution time and drifts. `xTaskDelayUntil` computes the next wake
time from the previous wake time, so the loop stays on a fixed 10 ms grid.
(`vTaskDelayUntil` is the old name; in IDF v6.1 it needs backward
compatibility switched on.)

**Walk us through the ISR. Why a notification and not a queue or semaphore?**
See section 7. A notification is the lightest `FromISR` mechanism: no queue
object, no copy. We only need "it happened", not data. The debounce is a
50 ms delay, which is exactly what you cannot do in an ISR.

**Which core does the button ISR run on?**
Core 0, because `gpio_install_isr_service()` is called from `app_main`, which
runs on core 0. So it cannot interrupt the control loop on core 1.

**What happens if `status_q` is full?**
The control task's `xQueueSend(..., 0)` fails immediately, and we count it as
a drop (`drops` in `stats`). Losing a telemetry line is always the right trade
against being late to a lamp. The next `state` is at most 500 ms away.

**Where is the bi-directional exchange?**
`cmd_q` in, `status_q` out. A `set_timing` command goes in on `cmd_q`; the
`ack` with the same `id` and the updated `state` come back on `status_q`.

**Why a mailbox on the junction but a mutex on the car for the same kind of hand-off?**
It depends on who is allowed to wait. On the junction the writer is the
priority-10 control task: with a mutex it could block on the priority-4
ESP-NOW task holding the lock, which is priority inversion. Priority
inheritance would bound that but not remove it. `xQueueOverwrite` on a
one-deep queue can never block. On the car neither side has a hard deadline,
so a mutex is simpler, and priority inheritance plus a 10 ms timeout bound
the worst case to one skipped update.

**How do you know you meet the deadline?**
We measure every period with a 1 µs timer: min/avg/max, histogram, and a miss
counter for anything over 11 ms, plus the worst execution time of the body.
We report the worst case, not just the average. The loop only stores numbers
in RAM; the priority-2 `rtstats` task on core 0 formats and sends them, so
measuring never prints from the loop. Result: 0 misses, worst period
10 652 µs, under load and through a WiFi outage (section 8).

**Isn't the load test trivially true? A priority-1 task can't preempt priority 10.**
Yes, by design: that is the property we are demonstrating, and the test
proves the configuration is right (the hog really is on the same core, and
really is lower). It was not free, though: the first time we ran it, the task
watchdog fired every 5 s because the hog starves core 1's idle task, and its
backtrace printout stalled core 1 for ~30 ms, one missed deadline per report.
The watchdog now watches only core 0's idle task; core 1's deadlines are
watched by our own miss counter. The stronger evidence is the margin: 413 µs
worst execution against a 10 ms period, and the stats staying flat while
core 0 is busy with WiFi reconnects and MQTT backlog.

**What happens if the host is unplugged, or WiFi drops?**
Nothing in the control path depends on either. The control task only ever
writes `status_q` with timeout 0, so with no host the queue fills and lines
are dropped. MQTT buffers the last 64 lines and reconnects with backoff
(1, 2, 4 ... 30 s). The heartbeat reports the link state.

**Why JSON? Why must every line start with `{`?**
Readable on a serial monitor, easy to debug, the same text goes to MQTT and
Grafana. UART0 is also the log console, so `{` is how the host tells protocol
from log. Encoding is `snprintf` into a fixed buffer (no heap); decoding uses
cJSON because input is untrusted. Over-long lines are thrown away whole, not
parsed as a truncated prefix.

**How does the car learn the cycle?**
The time between consecutive green-on edges *is* the cycle. Smooth it with an
EWMA, then time to green = cycle − time since the last green. If a cycle
differs from the estimate by more than 30%, the junction's timing changed, so
re-seed instead of averaging slowly. A single missed edge (cycle exactly
doubled) gets the benefit of the doubt once. Confidence is 0 until 2 cycles
and falls with variance.

**In connected mode, why not take the light colour from the broadcast too?**
The packet carries the colour of the approach currently being *served*, which
is usually not South. We can see South's lamp directly, and preferring what we
observe means the two sources check each other.

**Why is `espnow_phase_t` packed, and what is the alignment trap?**
Packed so its memory layout *is* the wire format. That puts `green_in_ms` at
byte offset 7, not 4-byte aligned. Passing `&phase.green_in_ms` to a function
expecting `int32_t*` would do unaligned 32-bit writes, which trap on Xtensa.
So we fill an aligned local and `memcpy` it in. `-Werror=address-of-packed-member`
catches it.

**The spec says `vTaskGetRunTimeStats()`. Why do you use `uxTaskGetSystemState()`?**
The formatted text from `vTaskGetRunTimeStats()` rounds to whole percent and
loses the core each task is pinned to. `uxTaskGetSystemState()` gives the raw
run-time counters, priorities and stack high-water marks; we compute the
percentages to 0.1% from the same data `vTaskGetRunTimeStats()` uses.

**`lamp_test` blocks the control loop for 4.8 s. Isn't that a deadline miss?**
It is a bench diagnostic, reachable only by an explicit command, acked before
it starts, and it stops the junction first. It runs inside the control task
because a diagnostic in another task would fight it for the same GPIOs. The
timing counters are reset afterwards so the evidence only covers normal
running.

**Why ADC1 and not ADC2?**
ADC2 shares hardware with the WiFi radio and cannot be read while WiFi is on.

**Why are the green lamps wired differently?**
A green LED drops about 3 V, so from a 3.3 V pin there was almost nothing left
across the resistor and they were barely visible. They run from 5 V (the
FireBeetle's VCC pin) through the LED into the GPIO, which sinks current to
light it: active low and open-drain, so the pin never drives high against
5 V. The polarity is one constant in `pins.h`.

**How did you choose stack sizes?**
Started generously, then checked the high-water marks reported in `rt`: the
least free stack each task has ever had. Every task kept at least 500 B
spare (`lights` 2348 of 3072, the hog 508 of 1024). The values are in
`docs/RESOURCES.md`. `rt` itself once overflowed a stack because its buffers
were locals; they are now static.

**Why no `ESP_ERROR_CHECK()` on the network path?**
It aborts and reboots on failure. A traffic light that reboot-loops because
its radio will not start is worse than one that runs without a radio. Network
failures log once and the board carries on with `wifi:false` in the
heartbeat. `ESP_ERROR_CHECK()` is still used for the lamps, buttons and ADC,
where a failure means the board genuinely cannot do its job.

**What does the junction do at power-up, or after a crash or watchdog reset?**
It comes up in a stopped state with every lamp red, and stays there until a
`start` command. A board that resets mid-demo restarts safe, never mid-phase.

**How do you guarantee two approaches are never green together?**
The FSM serves one approach at a time. The function that turns its state into
lamps sets every approach to red first, then lights at most one exception, so
there is no state in which two can be green. Every change of approach goes
through amber and a 2 s all-red gap. The host tests check "one green at a
time" for 2, 3 and 4 approaches.

**Is the task set schedulable?**
Core 1 is nearly empty. `lights` needs at most 413 µs every 10 ms, a
worst-case utilisation of about 4% (0.5% measured on average); the car's
`sensor` loop is 799 µs, about 8%. Everything else on core 1 is sporadic and
lower priority. `IDLE1` shows 99.4% of core 1 spare.

**Why no CRC or COBS framing?**
The protocol is text. JSON never contains a raw newline, so a newline is a
safe frame boundary: a corrupt or partial line fails to parse and is
dropped, and the next newline resyncs. Over-long lines are thrown away whole.
Commands are safe to send twice because they set values ("green = 8 s",
"broadcast off") rather than change them. With binary data or a noisy long
link we would add a CRC; for a USB cable and a broker it was not worth it.

**What happens if a sensor fails, or the junction changes its timing?**
A dead LDR means no edges. The model does not count down to zero for ever:
once more than two cycles are overdue it reports "unknown" with confidence 0.
A cycle more than 30% different from the estimate re-seeds the model, so a
new timing is learned in a couple of cycles. Both cases are host tests.

**Two boards, two clocks: how do you compare times?**
We never compare timestamps across boards. The car measures durations with
its own `esp_timer`, and the ESP-NOW packet carries durations ("green in
4200 ms"), not times.

**Who writes to the UART?**
`comms_tx` for every telemetry line and `rtstats` for the long `rt` reply,
sharing one mutex with a 200 ms timeout. Neither is on a timed path, and the
control tasks never touch the UART: they only queue to `status_q`.

**How did you test it?**
The three pure-logic modules (`lights_fsm`, `predict_model`, `timing`) have
no FreeRTOS, GPIO or clock, so they build and run on a laptop: 436,073 checks
in `test/`, including a recorded log replayed through the model. On the
hardware, the `stats`/`rt` captures in `docs/RESOURCES.md` under load, a
WiFi outage and a host stop.

**Tell us about a bug you found.**
lwIP. Symptom: the timing histogram showed ~250 periods 0.5 to 1.3 ms late,
with no misses. Evidence: `rt` listed lwIP's `tiT` task, priority 18, with
core -1 (unpinned). Cause: it could be scheduled on core 1 and preempt
`lights`. Fix: pin it to core 0 in `sdkconfig.defaults`. Confirmed: late
periods went from ~250 to 1.

**Where are the WiFi and MQTT credentials? What are the threats?**
In `menuconfig` (Kconfig with empty defaults); `sdkconfig` is in
`.gitignore`, so they are never in git. The biggest threat is fake commands:
anyone on the course broker can publish to `.../cmd`. Every command is
range-checked, and no command can make the FSM show two greens, but in a real
product we would use TLS with per-device credentials and authenticated
commands, plus flash encryption and secure boot so credentials and firmware
cannot be read or replaced.

**What would you change with another week?**
Confirm the timing on IO2 with a logic analyser or scope, as an independent
check of our software numbers. Authenticate commands over MQTT. Run the host
tests automatically on every push. Save each learned junction by location
("junction memory").
