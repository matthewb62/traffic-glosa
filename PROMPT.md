# Prompt for Claude Code

Paste everything below the line into Claude Code, opened in the `traffic-glosa` folder.

---

Build the complete codebase for our CS4447 Embedded Systems team project in this repo, from start to finish, in one go.

Read `CLAUDE.md`, `docs/DESIGN.md` and `docs/PROJECT_SPEC.md` fully first. Then skim `docs/wiring-guide.html` for how the hardware is physically laid out. `docs/DESIGN.md` is the source of truth for pins, timing rules, protocol, shared types, tasks and priorities. If you find something in it that's wrong for the hardware or for ESP-IDF v6.1, fix it in code and in `DESIGN.md` together, and list the change in your final summary.

**Goal:** an A1. Every rubric category in `PROJECT_SPEC.md` should score 5/5, and section 14 of `DESIGN.md` says what earns each one. The code will be read line by line by the examiners and explained by three students in a recorded interview. It must be correct, clear, modular, and commented where the reasoning isn't obvious (especially priorities, core pinning, ISR deferral and queue directions).

## How to work

- Make a task list from the build order below and work through all of it without stopping for my approval. Commit after each step with a clear message.
- After every firmware step, run `idf.py build` for the affected board(s) and fix all errors and warnings. After the logic steps, build and run the host unit tests. For the dashboard, start it with `--demo` and check it serves and updates.
- You can't flash hardware. Wherever behaviour can only be confirmed on the boards, write it into the bring-up checklist (step 12) rather than guessing.
- If ESP-IDF isn't available in your shell, say so at the start and still write everything carefully against the IDF v6.1 APIs.

## Build order

1. **Repo skeleton.** Create the layout in `DESIGN.md` §13: `common/` as an ESP-IDF component with its `Kconfig` (WiFi + MQTT settings, empty defaults); `junction/` and `car/` as ESP-IDF projects using it via `EXTRA_COMPONENT_DIRS`; `sdkconfig.defaults` per board (§12); `protocol.h` exactly as §8; `pins.h` and `config.h` per board; `.gitignore` (build/, sdkconfig, venv, `__pycache__`). Both projects must build with stub modules.
2. **Junction FSM (pure C) + tests.** `lights_fsm.c` implements §5 with no FreeRTOS calls, driven by `fsm_tick(ms)`. Test in `test/` with a Makefile and plain C asserts or Unity. Cover:
   - phase order with 2, 3 and 4 approaches
   - amber and all-red timings
   - the pedestrian latch, the crossing sequence and ignored repeat presses
   - `stop`/`start`, `set_timing` taking effect on the next green, and rush mode
   - green-time bounds rejected outside 2–30 s
3. **Car model (pure C) + tests.** `predict_model.c` implements §6. Tests:
   - generated cycles at 20 s and 40 s
   - ±200 ms jitter, a missed edge, and a timing change mid-run (fast re-adapt)
   - the green-sensor-only case, South never going green (unknown eta), and reset
   - a fixture loaded from the CSV fake-log format
4. **Common comms.** `protocol.c` (cJSON ⇄ structs for every message in §7, building `rt` from runtime-stats text) and `comms.c`:
   - UART0 driver: RX task parses lines into `cmd_msg_t`; TX task turns `status_msg_t` into JSON.
   - 1 s heartbeat, and an `ack` for every command (with `err` for bad or unknown ones).
   - Every TX'd message also goes to the MQTT link.
5. **Junction firmware.**
   - `lights.c`: 10 ms `vTaskDelayUntil` loop on core 1 at priority 10. Runs the FSM, drives GPIOs, toggles IO2, records timing, sends state on change and every 500 ms (timeout 0).
   - `pedestrian.c`: IRAM ISR → task notification → 50 ms debounce → crossing request.
   - `buzzer.c`: LEDC beeps.
   - `timing.c`: period min/avg/max, histogram, misses (period > 11 ms), execution max.
   - `load.c`: priority-1 hog on core 1.
   - The stats task sends `stats` every 1 s and `rt` on request.
6. **Car firmware.**
   - `sensor.c`: 10 ms loop at priority 10 on core 1, oneshot ADC1 on IO36/IO39. Self-calibrating thresholds with hysteresis and a 50 ms debounce; pushes a `light_event_t` per edge and exposes the raw values.
   - `predict.c`: wraps the model and sends `pred` every 200 ms.
   - `indicator.c`: LEDs + buzzer countdown.
   - `reset_button.c`: ISR → notification → model reset.
7. **ESP-NOW connected mode.**
   - Junction `espnow_tx.c`: broadcasts `espnow_phase_t` at 5 Hz when broadcast is on, with `green_in_ms` computed from the FSM for every approach.
   - Car `espnow_rx.c`: receive callback copies the packet into a mutex-protected latest-packet slot with a timestamp. The predictor uses it if it's under 1 s old (`src:"broadcast"`), otherwise the learned model.
   - WiFi stays in STA mode for MQTT on the same channel. Document the channel constraint in the README.
8. **MQTT + WiFi** (`mqtt_link.c`, priority 3, core 0, both boards):
   - Connect using Kconfig values; if they're empty, log once and stay offline without affecting anything else.
   - Publish telemetry to `cs4447/<team>/<dev>/telemetry`; subscribe to `.../cmd` and feed commands into `cmd_q`.
   - Keep a ring buffer of 64 messages while offline (oldest dropped) and flush it on reconnect.
   - Reconnect with backoff.
   - Report WiFi/MQTT status in `hb`.
9. **Web dashboard** (`host/`), exactly as `DESIGN.md` §11:
   - FastAPI + uvicorn + pyserial server: auto-detects ports or takes `--junction/--car`, auto-reconnects, ignores non-JSON lines, uses one WebSocket for state and commands, and has a `--demo` mode with built-in fake devices.
   - Single-page vanilla front end in `host/static/`: dark theme, built to impress on a projector.
     - Animated crossroads matching the physical layout.
     - Big car countdown with confidence and a learned/broadcast badge.
     - Live timing chart and histogram, highlighted while load is on.
     - `rt` resource table.
     - Every command as a control, each showing its ack.
     - Connection badges and a filterable log.
   - Also `fake_device.py` and `requirements.txt`, with pinned versions.
10. **Docs.**
    - `README.md`: install ESP-IDF v6.1, `menuconfig` for WiFi/MQTT, build/flash/monitor each board, set up a Python venv, run the dashboard (real and `--demo`), and troubleshooting (serial port names on macOS/Windows, CH340 driver, which board is on which port).
    - `docs/CODE_WALKTHROUGH.md`: per module, what it does, which task runs it at what priority and core and why, data flow through each queue (with a diagram in Mermaid or ASCII), and 3 likely interview questions with answers.
    - `docs/RESOURCES.md`: a resource-summary table template (task, priority, period/trigger, stack size, high-water mark, CPU %), with instructions to fill it from `idf.py size` and the dashboard's `rt` panel.
    - `docs/timing/README.md`: how to capture the timing evidence for the slides, with and without `load` and during WiFi/MQTT disconnects.
    - `docs/DEMO_SCRIPT.md`: a minute-by-minute 15-minute interview demo using these features, including broadcast off → learned fallback, unplug/replug, and the load test.
11. **Self-review against the rubric.** Go through `PROJECT_SPEC.md`'s seven mandatory requirements and six scoring categories one by one. For each, point to the files that satisfy it and fix any gap. Check every rule in `CLAUDE.md` is followed. Check no credentials are committed.
12. **Hardware bring-up checklist** in `docs/BRINGUP.md`: the order to flash and test on real boards. Cover:
    - blink each lamp with a test command
    - check both LDR readings drop when covered
    - check the crossing button and buzzer
    - run a full cycle, check the car prediction within 3 cycles
    - unplug/replug the host
    - `load on` shows no misses
    - broadcast off → learned
    - MQTT once broker details arrive

    Include a debug "lamp test" command (`{"t":"cmd","id":1,"cmd":"lamp_test"}`) that lights every lamp in turn for 300 ms, and add it to the protocol doc.

## When you finish

Give me a short summary covering:
- what was built
- how to run each part
- any changes made to `DESIGN.md` and why
- anything that can only be confirmed on hardware
