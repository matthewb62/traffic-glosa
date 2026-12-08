# CS4447 Embedded Real-Time Systems — Project (Draft)

*CS4447 Embedded Project Spec 2026-27 (draft)*

## Overview

This document sets out the end-of-block embedded software project for CS4447. The project is worth 40% of the embedded systems subject, which is itself worth 40% of CS4447, so the project counts for **16% of the overall module mark**.

## Summary

In teams of three, you will design and build a real-time embedded system of your own choosing. Be creative: for example, a battery management system (BMS), an HVAC controller, a traffic light junction controller, a motor positioning system, a reaction-time game, an alarm system, or anything else that has a real-time control element. The choice is yours, and originality is rewarded.

**Stretch goal (ESP32):** pin real-time tasks to one core and Wi-Fi/communications to the other, and justify the split.

## Platform

- Your project must run on **FreeRTOS** using **ESP-IDF** on the **Firebeetle-ESP32**.
- Code must be in a compiled language, preferably **C** (though C++ or Rust or another compiled language is acceptable).

## Mandatory Technical Requirements

1. **Multiple prioritised tasks.** At least three FreeRTOS tasks running at clearly different priorities. You must be able to explain and justify each priority choice.
2. **Interrupt service routines.** At least one ISR (e.g. button, timer, sensor or UART). ISRs must be kept short, with processing deferred to a task using a queue, semaphore or task notification (the `FromISR` APIs).
3. **Inter-task communication.** Data must move between tasks using queues, including at least one bi-directional exchange (e.g. commands in, status/data out).
4. **Real-time control.** The system must perform real-time data acquisition and control, and this must keep working correctly at all times, regardless of what else the system is doing.
5. **Sensor or actuator interface.** The system must interface to at least one electronic sensor or actuator (e.g. an LED). Sensors can be connected by GPIO, SPI or I2C, or read using the ADC.
6. **External interface.** The device must communicate with an external host (laptop or phone) over USB serial, Bluetooth or WiFi, using a simple protocol your team designs (binary message format, JSON, etc.). The host must be able to display data and send commands (e.g. start, stop, change a setpoint). Real-time control must continue correctly whether or not the host is connected, and the device should tolerate disconnects and reconnects.
7. **Evidence of timing.** You must show evidence that your system meets its timing requirements, for example by toggling a GPIO pin and measuring it with a logic analyser or oscilloscope, logging task timing, or showing that control deadlines are still met when a low-priority task is deliberately overloaded.

## Optional Cloud Reporting

A cloud back-end is provided for you: an MQTT broker (mosquitto) with Grafana dashboards on the ISE cloud server. No cloud development is required.

- Teams may publish telemetry to their own MQTT topics and subscribe to a command topic (e.g. start, stop, change a setpoint).
- The Wi-Fi/MQTT work must run in its own task at a suitable priority, and must never disturb the real-time control. Show in the interview that control deadlines are still met during network activity, disconnects and reconnects.
- The device should buffer data while the connection is down.
- Cloud reporting can replace or add to the host interface in requirement 6, and is credited under communication and innovation.
- Broker address, credentials and topic naming: **TBD**.

## Scoring

Projects are scored on a team basis. Each category is scored out of 5 points by each interviewer. The points are converted to a percentage, then weighted and averaged.

| Category | Weight |
|---|---|
| Planning and design | 10% |
| Project demonstration | 15% |
| Real-time implementation (tasks, priorities, ISRs, timing evidence) | 20% |
| Inter-task communication, host protocol and cloud reporting | 15% |
| Innovation and creativity | 25% |
| Code structure and quality | 15% |

| Points | % | Grade | Criteria |
|---|---|---|---|
| 5 | 90% | A1 | Excelled at goal |
| 4 | 76% | A2 | Solid implementation, largely right, with reservations |
| 3 | 62% | B2 | Acceptable execution but flawed |
| 2 | 50% | C2 | Basic attempt, minimal demonstration of acceptable results |
| 1 | 35% | D1 | Some idea of how it should work but no working implementation |
| 0 | 0% | F | Didn't even try |

All team members must be able to answer questions about any part of the code.

## Teams and Interviews

- Each team gets a **15-minute interview** to demonstrate the system, walk through the code, and answer questions on design and implementation.
- Interviews run on **Thursday Dec 17, 2026**, recorded using MS Teams.

## Deliverables and Submission

Submit the following by the deadline:

1. Zipped embedded source code.
2. Zipped host-side code (agent/app/script).
3. A short slide presentation for the interview, including:
   - your task and priority design,
   - ISR design,
   - protocol definition,
   - timing evidence,
   - a one-slide resource summary:
     - each task with its priority, period or trigger and stack size;
     - flash and RAM use (from `idf.py size`);
     - CPU load per task (from `vTaskGetRunTimeStats()`).

Only one submission per team. The submission must include a link to your team's GitHub repository, accessible to the lecturer. Code should be well designed, modular, commented and readable.
