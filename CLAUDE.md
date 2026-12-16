# CLAUDE.md

This repo is our CS4447 Embedded Systems team project: a traffic light junction (ESP32), a "car" ESP32 that learns the light cycle and predicts time to green, and a web dashboard.

Before changing anything, read:
- `docs/DESIGN.md`: the source of truth for pins, timing rules, protocol, shared types, tasks and priorities.
- `docs/PROJECT_SPEC.md`: the lecturer's spec and marking scheme.
- `docs/traffic-glosa_ wiring.html`: how the hardware is physically wired.

Rules:
- ESP-IDF v6.1, target `esp32`, C. Drivers are separate components in IDF v6 (`esp_driver_gpio`, not `driver`).
- Pins only in `pins.h`. Timings, priorities, cores and stack sizes only in `config.h`.
- ISRs only notify or queue (`FromISR`). Periodic tasks use `vTaskDelayUntil`. Control tasks never block on queues and never log in the timed path.
- Every protocol line on serial starts with `{`; everything else is log output.
- Never commit WiFi or MQTT credentials. They go in Kconfig with empty defaults.
- Keep code clear and commented: all three of us will be questioned on any line in a recorded interview.
- Don't change pins, the protocol or `protocol.h` without saying why and updating `docs/DESIGN.md` in the same commit.
