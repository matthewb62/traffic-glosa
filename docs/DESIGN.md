# CS4447 traffic light project: design (v2)

This is the source of truth for the code: what we're building, why, the hardware as wired, pins, timing rules, protocol, shared types, tasks, the dashboard, and how each part earns marks. The hole-by-hole wiring is in `docs/traffic-glosa_ wiring.html`.

- **Team:** Matthew, Luca, TJ.
- **Code + submission due:** Wed 16 Dec 2026, 23:59.
- **Recorded 15-minute interview:** Thu 17 Dec 2026, covering slides, a live demo, a code walkthrough and questions. Anyone can be asked about any line.

---

## 1. The idea (innovation is 25% of the mark)

Green Light Optimal Speed Advisory (GLOSA) tells a driver how long until a red light turns green. Car makers sell it (Audi's Traffic Light Information was first), but it only works where the city has connected its traffic lights to the network, which few cities have.

**Our pitch:** a car unit that learns any junction just by watching it, so it works at unconnected junctions too.

- At busy times, when every approach has traffic waiting, even adaptive junctions serve every phase in order. They behave close to a fixed cycle, so predictions are most reliable at peak times, when they're most useful.
- **Connected mode:** where a junction does broadcast its phase (ESP-NOW here), the car uses the broadcast. When the broadcast stops, it falls back to what it learned. Switching the broadcast off live in the demo shows exactly this.
- **Benefits:** less hard braking and idling, so lower fuel use and emissions, and smoother traffic.

## 2. System

| Part | Role |
| --- | --- |
| Junction ESP32 (FireBeetle DFR0478) | 4-approach traffic light with 2–4 approaches active, a pedestrian crossing (button + buzzer), and the hard real-time control loop |
| Car ESP32 (FireBeetle DFR0478) | Two GL5528 LDRs beside the junction's **South** red and South green lamps. Learns the cycle, predicts time to South green, counts down on two LEDs + a buzzer |
| Host: web dashboard | A Python server that bridges both USB serial ports to a browser dashboard over WebSocket. Shows everything live and sends every command |
| Cloud | Course MQTT broker (mosquitto) + Grafana on the ISE server. Both boards publish telemetry and take commands. Broker `mqtt://alderaan.software-engineering.ie` (port 1883, no login), team `glosa` |
| ESP-NOW | Junction → car broadcast of the current phase and time-to-green for every approach (connected mode) |

## 3. Hardware as wired (see `docs/traffic-glosa_ wiring.html`)

- Three 60-column breadboards are clipped into one square: **board T** (north), **board M** (the crossroads), **board B** (south). Rails run in + − + − order. Each board's **top − rail is GND** and **top + rail is 3V3**. The **bottom + rail is a 5 V bus** fed from the junction's VCC pin, used only by the junction's green lamps. Rails are split mid-board and bridged.
- Both FireBeetles are **plugged into the breadboards** across the channel at columns 43–60, with USB pointing east: the junction ESP32 on board T, the car ESP32 on board B.
- The GND rails of all three boards are tied together, so **both ESP32s share ground**. This is required, because the car reads light produced by the junction's lamps.
- **Red and amber lamps:** pin → 220 Ω → LED → GND, **active high**, push-pull.
- **Green lamps (all five junction greens and the car's go-soon LED):** 5 V → 220 Ω → LED anode, LED cathode → pin. **Active low, open-drain.** A green LED drops about 3 V, so from a 3.3 V pin only ~0.3 V was left across the resistor (~1.5 mA) and they were barely visible. From 5 V there is ~2 V across it (~8 mA). The pin is never driven high: open-drain either pulls it to GND (lit) or lets go (dark). When dark only a tiny leakage current flows, so the LED drops less than when lit (roughly 1.8–2.5 V rather than ~3 V), and the pad sits at VCC (about 4.7–5 V) minus that: **an estimated 2.2–3.2 V, worked out from the circuit, not measured.** That is under the ESP32's absolute maximum of 3.6 V (VDD + 0.3 V), and with the resistor and LED in the path at most microamps could reach the pin's protection diode, so it is a minor risk rather than a real one. A product would switch the greens through a transistor so the pin never sees 5 V. The LED must always be in that path: 5 V straight onto a pin would damage it. The polarity is one constant in each `pins.h` (`LAMP_GREEN_ACTIVE_LOW`, `LED_GO_SOON_ACTIVE_LOW`), so the code is the same either way.
- **5 V comes from each FireBeetle's VCC pin** (USB 5 V less a diode drop): the junction's VCC feeds the five junction greens, including South green on board B; the car's VCC feeds only its own go-soon LED. The two VCC pins are **never** joined (that would back-feed one USB port from the other), and 5 V **never** goes on a top + rail, which is 3V3 and feeds the LDR dividers and the crossing button's pull-up.
- Light heads sit at their compass points. North lamps are on board T, the pedestrian crossing is on board T, West and East are on board M, and South is on board B, next to the car's sensors.
- **Module check:** IO16 and IO17 (West red and amber) are only free on an **ESP32-WROOM** module; on a WROVER they're used by PSRAM. The team will confirm the module before flashing. Code must keep every pin in `pins.h`, so a move is a one-line change.

## 4. Pins

### Junction ESP32

| Lamp | Red | Amber | Green |
| --- | --- | --- | --- |
| North | IO25 (D2) | IO26 (D3) | IO27 (D4) |
| East | IO19 (MISO) | IO23 (MOSI) | IO18 (SCK) |
| South | IO14 (BCLK) | IO22 (SCL) | IO21 (SDA) |
| West | IO17 (LRCK) | IO16 (DI) | IO4 (DO) |
| Pedestrian | IO13 (D7) | — | IO5 (D8) |

| Other | Pin | Notes |
| --- | --- | --- |
| Crossing buzzer | IO15 (A4) | Drive with LEDC PWM at about 2 kHz, 50% duty (works for active or passive buzzers) |
| Crossing button | IO34 (A2) | Pressed = low. External 10 kΩ pull-up (IO34 is input-only, with no internal pull-up). Falling-edge interrupt |
| Timing probe | IO2 (D9) | Onboard LED. Toggle every control tick |

Greens (IO27, IO18, IO21, IO4, IO5) are open-drain, active low; see section 3. IO5 and IO15 are strapping pins: fine as outputs after boot. IO5 is sampled high at reset by its default pull-up, and the green wiring cannot pull it low while the pin is released, so the strap is unaffected. Don't use IO0, IO12, IO6–11, IO1/IO3, or IO32/33 (not on the header).

### Car ESP32

| Signal | Pin | Notes |
| --- | --- | --- |
| Red-lamp sensor | IO36 (A0), ADC1 | GL5528 LDR divider: 3V3 → LDR → pin, pin → 10 kΩ → GND. More light = higher reading. Sits beside **South red** |
| Green-lamp sensor | IO39 (A1), ADC1 | Same, beside **South green** |
| "Waiting" LED (red) | IO25 (D2) | On while stopped at red |
| "Go soon" LED (green) | IO26 (D3) | Blinks faster as predicted green approaches; solid while green. **Open-drain, active low:** car VCC → 220 Ω → LED → pin (section 3) |
| Countdown buzzer | IO13 (D7) | LEDC PWM. Short beeps in the last 3 s before predicted green |
| Reset-model button | IO27 (D4) | Pressed = low. **Internal pull-up**. Falling-edge interrupt. Clears the learned model |
| Timing probe | IO2 (D9) | Onboard LED. Toggle every sensor sample |

Use ADC1 only, because ADC2 doesn't work while WiFi is on. Use the oneshot ADC API with 12 dB attenuation.

## 5. Junction timing rules

One approach is green at a time, in the fixed order **N → E → S → W**, skipping inactive approaches.

| Setting | Default | Notes |
| --- | --- | --- |
| Green | 5 s | Per approach. `set_timing` allows 2–30 s; the change takes effect from that approach's next green |
| Amber | 3 s | Fixed |
| All-red gap | 2 s | After every amber |
| Pedestrian green | 6 s | Buzzer beeps every 500 ms during it |
| Rush mode | North green 10 s | Other approaches unchanged; `mode normal` restores them |
| Active approaches | 4 | 2 = N, E; 3 = N, E, S |

- One cycle with 4 approaches is 40 s; with 2 approaches it's 20 s.
- `espnow_phase_t` is `__attribute__((packed))` so its layout *is* the wire format. That puts `green_in_ms` at byte offset 7, which is not 4-byte aligned, so nothing may take a pointer into it -- `fsm_green_in_ms()` fills an aligned local and the result is `memcpy`ed in. On Xtensa an unaligned 32-bit write traps into the alignment handler rather than merely being slow; `-Werror=address-of-packed-member` catches it.
- A button press is latched; the button task debounces it for 50 ms. The crossing runs after the current amber + all-red: all vehicle lamps red, pedestrian green 6 s, then 2 s all-red, then the next approach. Extra presses in the same cycle are ignored.
- `stop`: all vehicle lamps red, pedestrian red. `start`: restart at N green.
- Pedestrian red is on whenever the crossing isn't running.
- The car watches **South**. With only N and E active, South never goes green; the car must report that (`light:"RED"`, `eta_green_ms:null`, low confidence) rather than predict nonsense.

## 6. Car prediction model

- **Watched approach:** `WATCHED_APPROACH = APP_S` in `car/config.h`. It must be one constant, so the car can be moved to another approach.
- **Input:** `light_event_t` edges from the two LDRs (which lamp turned on/off, and when).
- **Thresholds:** self-calibrating. Track the min/max of each channel, set the threshold at the midpoint with about 10% hysteresis, and ignore changes shorter than 50 ms (LDRs respond in tens of ms; room light flickers). Each raw reading is first a median of the last three samples, so a single spike (a loose jumper reading 4095) can never stretch the tracked span.
- **Cycle length:** the time between consecutive green-on events, smoothed with an EWMA, with variance tracked.
- **Time to green:** `cycle − (now − last_green_on)`, clamped at 0. While green, report green with eta 0. Use the measured green duration too, so the estimate is consistent during green.
- **Confidence:** 0 until 2 full cycles have been seen, then rising with cycles seen and falling with variance. Reset on a `reset_model` command or the button.
- **Timing changes mid-run:** if an observed cycle differs from the estimate by more than 30%, adapt quickly (re-seed the estimate) rather than slowly averaging in.
- **One sensor:** if the red sensor never changes, everything must still work from green-on/green-off edges alone.
- **Connected mode:** if an ESP-NOW packet arrived in the last 1 s, use `green_in_ms[WATCHED_APPROACH]` directly (`src:"broadcast"`), otherwise the model (`src:"learned"`). Keep learning in the background either way, which is what makes the fallback instant rather than needing three cycles to warm up.
  - The broadcast replaces `eta_green_ms` and sets `conf` to 1.0, because the junction is authoritative about its own timing. It does **not** replace `light`: the packet reports the colour of whichever approach is currently served, which is usually not the one this car is parked on, and we can see our own lamp directly. Preferring what we can observe over what we would have to derive also means the two modes check each other -- if the badge reads `broadcast` and the colour still matches the lamp, both halves are working.
  - `cycles` and `cycle_ms` always describe the learned model, even while the broadcast is in use, so the dashboard can show it staying warm.
  - A `green_in_ms` of `-1` (junction stopped, or this approach not in the rotation) is passed straight through as unknown rather than quietly reverting to a learned guess the junction has just contradicted.
- **Fake test data:** a CSV with one row per change, columns `t_ms,lamp,state`, e.g. `0,GREEN,ON` / `5000,GREEN,OFF` / `5000,RED,ON`.

## 7. Protocol

- Newline-delimited JSON over USB serial (UART0, 115200 baud), at most 256 bytes a line. **Exception:** `rt` carries one object per task and is allowed up to 2048 bytes (`PROTO_RT_LINE_MAX`; about 18 tasks at ~70 bytes each); every other message fits in 256 (`PROTO_LINE_MAX`). UART0 is also the log console: **every protocol line starts with `{`**, and the host ignores all other lines.
- The same JSON goes to MQTT.
- Every message has `t` (type), `dev` (`junction` or `car`), `seq` and `ms` (uptime).
- Every host command has an `id`, and the device always replies `ack` with the same `id`, `ok`, and `err` when not ok.
- Heartbeat every 1 s. The host treats 3 s of silence as disconnected; the device keeps running either way.
- `wifi_set` in the heartbeat is false when no WiFi SSID was set in menuconfig, so the host can say "WiFi not set up" instead of just "offline". `wifi` is whether the board is on the network right now.
- Unknown fields and commands are ignored, with `ack ok:false err:"unknown"`.

| Direction | `t` | Example |
| --- | --- | --- |
| Junction → host | `state` | `{"t":"state","dev":"junction","seq":41,"ms":53210,"approach":"N","light":"GREEN","remaining_ms":4200,"ped":"RED","ped_waiting":false,"n_active":4,"mode":"normal","running":true,"broadcast":true,"load":false,"green_ms":[5000,5000,5000,5000]}`. Sent on every change and every 500 ms |
| Car → host | `pred` | `{"t":"pred","dev":"car","seq":12,"ms":53300,"watching":"S","light":"RED","eta_green_ms":5400,"conf":0.82,"src":"learned","cycles":3,"cycle_ms":40020,"raw":[1830,410]}`. Sent every 200 ms |
| Either → host | `hb` | `{"t":"hb","dev":"car","seq":13,"ms":54000,"wifi_set":true,"wifi":true,"mqtt":false,"heap":181234}` |
| Either → host | `ack` | `{"t":"ack","dev":"junction","id":7,"ok":true}` |
| Either → host | `stats` | `{"t":"stats","dev":"junction","period_us":{"min":9990,"avg":10000,"max":10042},"exec_us":{"max":38},"misses":0,"drops":0,"load":true,"hist":[0,0,5210,3,0,0,0,0]}`. Every 1 s, and on request |
| Either → host | `rt` | `{"t":"rt","dev":"junction","tasks":[{"name":"lights","prio":10,"core":1,"cpu":0.4,"stack_free":1820}]}`. From `vTaskGetRunTimeStats` + `uxTaskGetStackHighWaterMark`. On request |
| Host → junction | `cmd` | `start`, `stop`, `set_timing` (`approach`, `green_ms`), `set_approaches` (`n` 2–4), `mode` (`normal`/`rush`), `broadcast` (`on`/`off`), `load` (`on`/`off`), `stats`, `rt`, `lamp_test` (optional `approach`), `pin_dump` |
| Host → car | `cmd` | `start`, `stop`, `reset_model`, `stats`, `rt` |

Example command: `{"t":"cmd","id":7,"cmd":"set_timing","approach":"S","green_ms":8000}`

`pin_dump` (`{"t":"cmd","id":1,"cmd":"pin_dump"}`) is the other bench diagnostic. It prints, for all 14 lamp pins plus the buzzer, the level we last **commanded** beside the level the **pad actually reads**, and then the full `gpio_dump_io_configuration()` register dump (direction, pulls, drive strength, open-drain, and whether the pad is on its GPIO function or has been claimed by a peripheral through the GPIO matrix). The commanded-vs-actual column is the point: it separates "our code is driving this pin high" from "something else is holding the pad up", which look identical from outside the box. Because it prints a screenful, it runs on the **reporting task at priority 2 on core 0**, not in the control loop — the control task only sets a flag through `rtstats_request_diag()`. The junction keeps cycling throughout, deliberately, so the pins are dumped in the state they are really in. This is also why lamp pins are configured `GPIO_MODE_INPUT_OUTPUT` rather than `GPIO_MODE_OUTPUT`: an output-only pin on the ESP32 has its input buffer disabled and `gpio_get_level()` then always returns 0, which would make the diagnostic lie.

`lamp_test` (`{"t":"cmd","id":1,"cmd":"lamp_test"}`) is a bench diagnostic: it stops the junction, lights all 14 lamps in turn for 300 ms each (N, E, S, W, then pedestrian red and green), chirps the buzzer, and resets the timing counters. It runs inside the control task — a diagnostic driven from another task would be fighting the control task for the same GPIOs — so it blocks the control loop for about 4.8 s. That is acceptable only because it is reachable solely by explicit host command, is acked before it starts, and stops the junction first. It switches every lamp off before it starts, so the phase that was showing does not stay lit underneath it.

With an `approach` field (`{"t":"cmd","id":1,"cmd":"lamp_test","approach":"E"}`) it tests that one head slowly, to chase a wiring fault: every other lamp dark, then five 5 s steps (all dark, red only, amber only, green only, all dark), so about 25 s. Only one pin is ever high, so any second LED that glows during a step is a sneak path on the breadboard, not the firmware. The field was added as optional so the original command is unchanged; an invalid approach is acked `bad_args`. The bench console sends it with `e` (East) or `lt <N|E|S|W>`.

MQTT topics: `cs4447/glosa/<dev>/telemetry` (publish) and `cs4447/glosa/<dev>/cmd` (subscribe), where `<dev>` is `junction` or `car`. Every line a board sends over serial is also published, except `rt` (over 256 bytes, on request only), so the topic and the serial stream carry the same telemetry. A command published to `.../cmd` goes through `comms_submit_cmd()`, the same function the serial RX task uses, so it is parsed, queued and acked identically; the ack comes back on `.../telemetry`. QoS 0 throughout: telemetry is replaced every second, so a resend would only deliver something already stale.

Simulated data never uses these topics. Simulated boards (Wokwi, built with the team name `glosa-simulation`, and `server.py --demo --mqtt`) publish under `cs4447/glosa-simulation/...`, so they can never be mistaken for the real boards.

#### MQTT link (`common/mqtt_link.c`)

- **No WiFi set up, no network.** No SSID or password is committed. With the SSID empty the board logs one line saying how to set it in menuconfig, sends `wifi_set:false` in the heartbeat, and runs offline with ESP-NOW on its fixed channel. A default SSID would have made every board that lacks the password search for the hotspot for ever, hopping channels and breaking ESP-NOW.
- **Outbox: 64 lines, oldest dropped.** `mqtt_link_publish()` copies the line into a fixed ring of 64 × 256-byte slots (about 16.5 KB of static RAM) and returns; it never touches the network, so the comms tasks cannot be held up by it. The ring is guarded by a spinlock held for one `memcpy` only. At about 4 lines/s (junction) and 7 lines/s (car), 64 slots hold the last 10–15 s of an outage; anything older is dropped on purpose, because recent telemetry is worth more than stale.
- **The `mqtt` task (priority 3, core 0)** sleeps until notified (a new line, a connect or disconnect, or WiFi returning), sends the outbox while connected, and owns reconnecting. esp-mqtt's own socket task runs alongside it at the same priority, pinned to core 0 by `sdkconfig.defaults` (`CONFIG_MQTT_USE_CORE_0`), and so are lwIP's `tiT` task (priority 18, unpinned by default) and the FreeRTOS timer task, so nothing with a radio in it runs on the real-time core.
- **Reconnect with backoff.** esp-mqtt's fixed-interval auto-reconnect is off. After a failed attempt or a dropped link the task waits 1 s, then 2, 4, 8, 16, and 30 s at most. It does not try at all while WiFi is down, and when WiFi comes back it reconnects at once instead of finishing the backoff. Keepalive is 10 s, so a dead link is noticed in about 15 s rather than esp-mqtt's default 2 minutes.
- **Never fatal.** Every MQTT set-up failure logs once and leaves the board running without MQTT, like the WiFi path.

## 8. Shared types (`common/include/protocol.h`)

```c
typedef enum { APP_N, APP_E, APP_S, APP_W, APP_COUNT } approach_t;
typedef enum { LIGHT_RED, LIGHT_AMBER, LIGHT_GREEN } light_t;

typedef enum {
    CMD_START, CMD_STOP, CMD_SET_TIMING, CMD_SET_APPROACHES, CMD_MODE,
    CMD_BROADCAST, CMD_LOAD, CMD_STATS, CMD_RT, CMD_RESET_MODEL,
    CMD_LAMP_TEST, CMD_PIN_DUMP
} cmd_type_t;

typedef struct {
    uint32_t   id;        // echoed in the ack
    cmd_type_t type;
    approach_t approach;  // CMD_SET_TIMING; CMD_LAMP_TEST (APP_COUNT = all lamps)
    uint32_t   value;     // green_ms, approach count, mode (0 normal, 1 rush) or on/off
} cmd_msg_t;

typedef enum { MSG_STATE, MSG_PRED, MSG_ACK, MSG_STATS } msg_type_t;

typedef struct {
    uint32_t min_us, avg_us, max_us, exec_max_us, misses, drops;
    bool     load;
    uint16_t hist[8];     // period buckets, bounds in config.h
} timing_stats_t;

typedef struct {
    msg_type_t type;
    uint32_t   ms;
    union {
        struct { approach_t approach; light_t light; uint32_t remaining_ms; light_t ped; bool ped_waiting;
                 uint8_t n_active; bool rush, running, broadcast, load; uint32_t green_ms[APP_COUNT]; } state;
        struct { approach_t watching; /* which approach this car is parked on */
                 light_t light; int32_t eta_green_ms; /* -1 = unknown */ uint8_t conf_pct; bool from_broadcast;
                 uint16_t cycles; uint32_t cycle_ms; uint16_t raw[2]; } pred;
        struct { uint32_t id; bool ok; char err[24]; } ack;
        timing_stats_t stats;
    };
} status_msg_t;

typedef struct {          // car only: sensor task -> prediction task
    light_t lamp;         // LIGHT_RED or LIGHT_GREEN sensor
    bool    on;
    int64_t t_us;         // esp_timer_get_time()
} light_event_t;

typedef struct __attribute__((packed)) {   // junction -> car over ESP-NOW
    uint8_t  version;                 // 1
    uint8_t  approach;                // approach_t currently served
    uint8_t  light;                   // light_t of that approach
    uint32_t remaining_ms;
    int32_t  green_in_ms[APP_COUNT];  // per approach: 0 while green, -1 if inactive
    uint32_t seq;
} espnow_phase_t;
```

The `rt` message is built as text straight from the runtime-stats output in the low-priority stats task; it needs no struct. It is sent with `comms_send_line()` rather than through `status_q`, because an `rt` line can be four times `PROTO_LINE_MAX` and `status_msg_t` is a fixed-size queue item.

`eta_green_ms` is `-1` in the struct and `null` on the wire. The dashboard has to distinguish "don't know" from "go now", and a bare `-1` would be a trap for whoever reads the field next.

## 9. Modules, queues, tasks

Each board's `main.c` creates the queues, passes them in, and creates every task, so priorities live in one place. No globals cross module boundaries.

Shared modules in `common/` are told their priority, core and stack through a `task_cfg_t` (`common/include/task_cfg.h`) that `main.c` fills from the board's own `config.h`. That is why their `_start()` functions take an extra argument: the `common` component deliberately contains no priority, core or stack number of its own, so each board's whole schedule stays readable in its own `main.c` rather than being split across a shared library.

| Module | Public functions |
| --- | --- |
| `common/protocol` | JSON ⇄ structs (`cJSON`) |
| `common/comms` | `void comms_start(QueueHandle_t cmd_q, QueueHandle_t status_q, const char *dev, const task_cfg_t *cfg)`: UART RX/TX tasks, heartbeat, forwards status to MQTT. Also `comms_send_line()` for pre-formatted lines (`rt`) |
| `common/mqtt_link` | `void mqtt_link_start(QueueHandle_t cmd_q, const char *dev, const task_cfg_t *cfg)`: WiFi bring-up, the MQTT task, a 64-line outbox (oldest dropped), reconnect with backoff, commands into `cmd_q` via `comms_submit_cmd()`. `mqtt_link_publish()` is called for every line comms sends |
| `junction/lights_fsm` | **Pure logic, no FreeRTOS:** `fsm_init`, `fsm_tick(ms)`, `fsm_command(...)`, `fsm_request_crossing`, `fsm_outputs(...)` |
| `junction/lights` | `void lights_start(QueueHandle_t cmd_q, QueueHandle_t status_q, const task_cfg_t *cfg)`: the 10 ms control task driving GPIOs from the FSM |
| `junction/pedestrian` | `void pedestrian_start(void)`: ISR → task notification → debounce → `lights_request_crossing()` |
| `common/buzzer` | The LEDC primitive: `buzzer_init()`, `buzzer_set()`. Shared, because both boards have a buzzer wired identically |
| `junction/buzzer_pattern` | The junction's beep *pattern*: crossing beeps, derived from the FSM phase inside the control tick, plus the lamp-test chirp |
| `common/timing` | Records a periodic loop's period and execution time; `timing_get(timing_stats_t*)`, `timing_request_reset()`. In `common/`, not `junction/`, because the car's 10 ms sensor loop needs identical instrumentation — the bucket bounds and the deadline are passed in from each board's `config.h` via `timing_init()`, so this module holds no timing constants of its own |
| `common/rtstats` | The reporting task: `stats` every 1 s, `rt` on request. `rtstats_request_stats()` / `rtstats_request_rt()` are called from a control task and only set a flag |
| `junction/espnow_tx` | `espnow_tx_start(cfg)`, `espnow_tx_publish(phase, enabled)`. Broadcasts `espnow_phase_t` at 5 Hz when broadcast is on. The control task hands the phase over through a **one-deep mailbox** (`xQueueOverwrite`/`xQueuePeek`), never a mutex: the producer is the priority-10 control task and must never be made to wait on a priority-4 consumer |
| `junction/load` | Priority-1 CPU hog, toggled by `load on/off` |
| `car/sensor` | `void sensor_start(QueueHandle_t event_q, const task_cfg_t *cfg)`, plus `sensor_get_raw()` / `sensor_get_thresholds()` |
| `car/predict_model` | **Pure logic, no FreeRTOS** |
| `car/predict` | `predict_start(event_q, cmd_q, status_q, cfg)`, `bool predict_get(light_t*, int32_t *eta_ms, uint8_t *conf_pct)`, `predict_reset_model()` |
| `car/indicator` | LEDs + buzzer countdown; polls `predict_get()` every 100 ms |
| `car/espnow_rx` | `espnow_rx_start()`, `espnow_rx_get(out, age_ms)`. No task at all: the ESP-NOW receive callback validates length and version, copies the packet into one **mutex-protected** slot and timestamps it. A mutex is right here and wrong on the junction side, because neither the callback nor the predictor has a deadline -- the choice follows from who is allowed to wait |
| `car/reset_button` | ISR → notification → `predict` reset |

Queue sizes: `cmd_q` 8, `status_q` 16, `event_q` 16. Control tasks send with **timeout 0** and count drops.

| Board | Task | Priority | Core | Trigger | Why |
| --- | --- | --- | --- | --- | --- |
| Junction | Light control | 10 | 1 | `vTaskDelayUntil` 10 ms | Safety-critical; must never miss a tick |
| Junction | Pedestrian handler | 8 | 1 | ISR notification | Fast response, but deferred out of the ISR |
| Junction | Serial RX / TX | 5 | 0 | UART / queue | Host link; can wait |
| Junction | ESP-NOW broadcast | 4 | 0 | 200 ms | Nice to have |
| Junction | MQTT + WiFi | 3 | 0 | Task notification / 500 ms | Slow, bursty network; esp-mqtt's socket task also on core 0 |
| Junction | Stats / runtime stats | 2 | 0 | 1 s | Reporting only |
| Junction | Load hog (test only) | 1 | 1 | `load on` | Proves priorities protect control |
| Car | Sensor sampling | 10 | 1 | `vTaskDelayUntil` 10 ms | Data acquisition must be periodic |
| Car | Prediction | 6 | 1 | `event_q` | Per event, short |
| Car | Indicator | 5 | 1 | 100 ms | Human-visible output |
| Car | Serial, ESP-NOW RX, MQTT, stats | 2–5 | 0 | Events | Communications |

Pinning real-time tasks to core 1 and WiFi/comms to core 0 is the spec's ESP32 stretch goal. Justify it in comments and in the walkthrough.

## 10. Real-time rules (marked under real-time implementation, 20%)

- ISRs only set a flag or call a `FromISR` API (notification or queue). They're `IRAM_ATTR`, with no logging.
- Periodic tasks use `vTaskDelayUntil`.
- Control tasks never block on a queue.
- No `printf`/`ESP_LOG` in priority 8+ tasks in the timed path. Record numbers and report them from the stats task.
- Control keeps working correctly when the host is unplugged, WiFi drops, MQTT reconnects, or `load on`.
- **Network bring-up is never fatal.** There is no `ESP_ERROR_CHECK()` anywhere on the WiFi, MQTT or ESP-NOW path on either board. Every call is checked; the first failure logs once, abandons that subsystem and returns, and the board carries on with `wifi:false` in the heartbeat. A board that boot-looped because its radio would not start would be strictly worse than one running the junction with no radio: the lamps are the safety-critical part and the network is a convenience. Concretely, `mqtt_link_net_ready()` gates the `espnow_*` modules, a NULL phase mailbox makes `espnow_tx_publish()` a no-op for the control task, and `espnow_rx_get()` returning false is already how the predictor reads "no broadcast -- use the learned model". `ESP_ERROR_CHECK()` is still used for the lamps, the button and the ADC, where a failure means the board genuinely cannot do its job.

### Timing evidence

The team decided to use software timing logs instead of a logic analyser; say so in the interview.

- **Period:** every control-loop period measured with `esp_timer_get_time()`, giving min / avg / max, an 8-bucket histogram and a deadline-miss counter (period > 11 ms). Plus the execution time of each tick.
- **`load on`:** must show no change in the control loop's stats.
- **Diagnostics never pollute the evidence.** `lamp_test` and `pin_dump` both call `timing_request_reset()` when they finish, so the counters only ever describe normal running. The reset is a flag that the measuring loop actions itself at the top of its next tick: `timing.c` needs no lock precisely because exactly one task writes it, and letting a diagnostic on another task clear the counters directly would throw that invariant away. A reset deliberately keeps the bucket configuration and the `load` label, which describe how the measurement was set up rather than what it measured -- re-initialising instead would have made a post-lamp-test capture claim `load:false` while the hog was still running.
- **Probe:** IO2 toggles every tick, so the timing can still be scoped if someone lends us a logic analyser.
- **`rt`:** CPU % per task and stack high-water marks for the resource slide. `idf.py size` gives flash/RAM.

## 11. Web dashboard (`host/`)

- **Server:** Python 3.10+ with FastAPI + uvicorn + pyserial (and `pyserial-asyncio` or threads).
  - Auto-detects or takes `--junction PORT --car PORT`, reconnects on unplug, parses `{`-lines, and ignores the rest.
  - Fans messages out to browsers over one WebSocket and forwards commands back with ids.
  - `--demo` runs built-in fake devices, so the dashboard works with no hardware.
  - `--mqtt` connects to the course broker (paho-mqtt, its own thread, reconnecting 1–30 s) and records every telemetry message into SQLite: `host/data/history-real.db` for `cs4447/glosa/...` and `host/data/history-sim.db` for `cs4447/glosa-simulation/...`. Two files, so simulated data cannot reach a graph of the real boards even through a query bug. Without `--mqtt` the server stays offline but still serves saved history. Nothing is pruned.
  - `--demo --mqtt` makes the fake boards publish every line to `cs4447/glosa-simulation/<dev>/telemetry`, through the same connection. The server records them back from the broker, so the whole chain (board → broker → server → History) can be tested with no hardware. Their heartbeats then report `wifi_set`, `wifi` and `mqtt` as a connected board would; plain `--demo` reports "WiFi not set up".
  - **History is placed on the board's clock.** Each message is stored at `offset + ms/1000`, where `offset` is the smallest (arrival time − `ms`/1000) since that board booted. A line buffered during an outage arrives late but lands where it happened; `ms` going backwards marks a reboot. Each server start also opens a new boot number, because the laptop cannot know whether a board rebooted while it was off, and reusing a number would interleave two runs whose clocks both start near 0.
  - `GET /api/history?source=real|sim&minutes=N` returns the four History series, computed from the stored messages when asked (`host/history.py`, tested by `host/test_history.py`):
    - **Prediction error:** each time the car sees South turn green, the countdown it showed 10 s earlier compared with when green came, on the car's clock only, tagged `broadcast` or `learned`.
    - **Deadline misses:** the increase in each board's `misses` total per minute (a total that drops was reset), the worst period, and whether `load` was on.
    - **Links:** spans of online / WiFi only / offline / not set up, and no data where heartbeats stop for over 3 s.
    - **Learning:** the car's confidence, learned cycle length and cycle count, one point per 5 s.
  - **History tab** (`host/static/history.js`): laid out like Engineering's Timing card. Four figures (countdown error, missed deadlines, connection drops, the car's confidence), each with an (i) pop-up holding the plain question and the detail behind it; then one main chart, countdown accuracy, and a timeline on the same axis (each board's link, broadcast, stress test, missed minutes, confidence). One crosshair and readout run through both: the readout uses each row's own name and order with a swatch of its mark, grouped as on the page, the crosshair rings the countdown dot being read and marks every lane, and the readout flips to the left of the crosshair near the right edge. Confidence is grey while broadcast (the car is told the answer) and blue for its own guess; countdown error is said as "early"/"late", never as a sign. Real / Simulation (default Real) and This run (default: back to the first quiet gap of 5 min) / 15m / 1h / 6h / All in one row above; the figures count only what is on screen; refetches every 5 s only while open. Link states use blue for online, not green, because green next to amber is too close for red-green colour blindness.
  - **Look:** a night road seen from an in-car display. Every colour, type size and radius is a token at the top of `style.css`, and `junction.js`, `charts.js` and `history.js` read the same tokens, so nothing is hard-coded twice. One graphite ramp, one accent (`#4a90e2`) used only for the broadcast link and the running state; red/amber/green only for signal lamps and status dots. Type 12/13/15/20/28 plus the countdown, weights 400/500, at most two sizes per card, spacing on a 4 px grid. The map has three-lamp signal heads and a neutral car that approaches the south stop line at the advised speed (its distance is 30 km/h x time to green, standing in for GPS, shown beside it; each new car noses in from the bottom edge (a quarter of it showing, behind the dock) and covers the visible road by the time South turns green; one car leaves per green), and a "Junction controller" box from which the broadcast link runs to the car with pulses showing the direction; the countdown card is placed in map coordinates in the corner below the east road, so it never covers a road at any window size. Depth comes only from what floats over the map: the map fills the window with the roads running off every edge, the four buttons are a floating glass dock (blurred, translucent, soft neutral shadow), the countdown card uses the same glass and moves up if it would meet the dock, the car, signal heads and controller box cast soft drop shadows, and a dark vignette pushes the screen edges back. Engineering and History stay flat. Engineering keeps its four cards in a 3:2 / 2:3 grid with Timing as the main chart.
  - The page and its static files are served with `Cache-Control: no-cache`, and each server start stamps the page's `.css`/`.js` links with a new `?v=`, so a browser never mixes an old `style.css` or `app.js` with a new page after a pull.
- **Front end:** a single page, vanilla HTML/CSS/JS with no build step, served by the server. It should look great on a laptop projector, dark theme, and include:
  - **Junction view:** an animated top-down crossroads with N/E/S/W light heads and the pedestrian crossing, matching the physical layout. It shows the current phase, a time-remaining ring, rush mode and active approaches.
  - **Car view:** a big countdown to South green, a confidence bar, the source badge (`learned` / `broadcast`), cycles learned, the cycle length, and live raw LDR readings with thresholds.
  - **Timing panel:** a live chart of control-loop period (min/avg/max), the histogram, the miss counter, and a highlighted state while `load` is on.
  - **Resource panel:** the `rt` table (task, priority, core, CPU %, stack free).
  - **Controls:** start/stop, green-time sliders per approach, approaches 2/3/4, rush mode, broadcast on/off, load on/off, reset model, request stats. Each shows its ack.
  - **Connection badges per board** (serial, WiFi, MQTT, last heartbeat), plus a message log that can be filtered.
- **Charts:** use a small CDN library (e.g. uPlot or Chart.js) or hand-rolled SVG. Nothing that needs npm.
- **`fake_device.py`:** realistic `state`/`pred`/`stats` lines, usable on its own or via `--demo`.

## 12. Conventions

- ESP-IDF **v6.1**, target `esp32`. In IDF v6 the drivers are separate components: `esp_driver_gpio`, `esp_driver_uart`, `esp_driver_ledc`, `esp_adc`, `esp_timer`, `esp_wifi`, `nvs_flash`, `esp_netif`, `esp_event`.
- **cJSON and esp-mqtt are NOT core components in v6.1.** Both moved to the component registry, so they are declared in `common/idf_component.yml` as `espressif/cjson` and `espressif/mqtt` and downloaded into `managed_components/` on the first build of each board — which therefore needs network access. `dependencies.lock` is committed so the whole team builds the same versions.
- Periodic tasks use **`xTaskDelayUntil()`**, not `vTaskDelayUntil()`. The latter is a backward-compatibility macro that needs `configENABLE_BACKWARD_COMPATIBILITY`, which is off by default in v6.1.
- `rt` is built from `uxTaskGetSystemState()` rather than the `vTaskGetRunTimeStats()` text the spec names, because the formatted version loses the per-task core and pre-rounds the percentages. Core affinity comes from `xTaskGetCoreID()`, not `TaskStatus_t::xCoreID`, which only exists when `configTASKLIST_INCLUDE_COREID` is set.
- Pins only in `pins.h`; timings, priorities, cores, stack sizes and queue lengths only in `config.h`.
- `sdkconfig.defaults` per board: FreeRTOS run-time stats + trace facility on, a 1000 Hz tick (finer timing), and the stack overflow check. WiFi config storage in NVS and PHY calibration storage are both off, because any flash write stalls the real-time core as well (the flash cache is shared by both cores). On the junction the task watchdog does not watch `IDLE1`, because `load on` starves it on purpose and the watchdog's report would stall core 1 for ~30 ms; core 1's deadlines are watched by `misses`.
- WiFi SSID/password and MQTT user/pass go in a Kconfig menu with **empty defaults**, never committed. Only the broker URI and team name (`glosa`) have defaults, because they are public and the same for all of us.
- Functions are named `module_action()`, constants `UPPER_CASE`, and the `ESP_LOG` tag is the module name.
- Every file starts with a comment saying what it does. Every task gets a comment with its priority, core and why.
- Git: small commits with clear messages; `main` always builds.

## 13. Repo layout

```
traffic-glosa/
├── CLAUDE.md
├── README.md                  setup, build, flash, run dashboard, demo script
├── common/                    ESP-IDF component used by both boards
│   ├── include/ protocol.h comms.h mqtt_link.h timing.h rtstats.h buzzer.h task_cfg.h
│   ├── protocol.c  comms.c  mqtt_link.c  timing.c  rtstats.c  buzzer.c
│   ├── Kconfig  CMakeLists.txt  idf_component.yml
├── junction/                  ESP-IDF project
│   ├── CMakeLists.txt  sdkconfig.defaults
│   └── main/ main.c lights.c lights_fsm.c pedestrian.c buzzer_pattern.c espnow_tx.c load.c pins.h config.h CMakeLists.txt
├── car/                       ESP-IDF project
│   ├── CMakeLists.txt  sdkconfig.defaults
│   └── main/ main.c sensor.c predict.c predict_model.c indicator.c espnow_rx.c reset_button.c pins.h config.h CMakeLists.txt
├── test/                      host unit tests: test_lights_fsm, test_predict_model,
│                              test_timing, test_util.h, fixtures/, stub/,
│                              Makefile + run_tests.sh (no ESP-IDF needed)
├── host/                      server.py  fake_device.py  static/ (index.html, app.js, style.css)  requirements.txt
├── tools/                     package_submission.py (the two submission zips, via git archive)
├── presentation/              interview slides (index.html, glosa-slides.pdf), video, PRESENTING.md
└── docs/                      DESIGN.md  PROJECT_SPEC.md  traffic-glosa_ wiring.html
                               CODE_WALKTHROUGH.md  RESOURCES.md (incl. timing capture)
```

## 14. Rubric map

| Category (weight) | What earns it here |
| --- | --- |
| Innovation (25%) | Learning GLOSA at unconnected junctions; connected/learned fallback shown live; dashboard; MQTT/Grafana |
| Real-time implementation (20%) | ≥3 justified priorities, short ISRs with deferred handling, `vTaskDelayUntil`, core pinning, timing stats + `load` test, IO2 probe |
| Demo (15%) | Physical crossroads, dashboard, unplug/replug, load test, broadcast off → learned fallback |
| Inter-task comms + protocol + cloud (15%) | `cmd_q` in / `status_q` out on both boards, `event_q` on the car, JSON protocol with acks/heartbeat, MQTT with offline buffering, ESP-NOW |
| Code quality (15%) | Modular files; pure-logic FSM, model and timing instrumentation with host unit tests that build with nothing but `cc` and `make` (`test/`, ~436 000 assertions); comments; config in one place; README |
| Planning and design (10%) | This document, `CODE_WALKTHROUGH.md`, `RESOURCES.md`, slides content |
