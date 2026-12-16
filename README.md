# traffic-glosa — CS4447 team project

Repository: https://github.com/matthewb62/traffic-glosa

A traffic light junction on one ESP32, and a "car" on a second ESP32 that
learns the junction's cycle just by watching two LDRs and tells the driver how
long until green.

- `docs/DESIGN.md` — the source of truth for pins, timing, protocol and tasks
- `docs/PROJECT_SPEC.md` — the lecturer's spec and marking scheme
- `docs/traffic-glosa_ wiring.html` — hole-by-hole wiring

**Build status:** junction and car firmware both build and run on the
hardware, including the ESP-NOW connected mode and MQTT.

---

## Host unit tests

The pure-logic modules are tested on a laptop, with no ESP-IDF environment
and no hardware:

```sh
cd test
make              # or ./run_tests.sh on a machine with no make
```

See `test/README.md` for what each suite covers and which real bugs they
caught.

## Web dashboard

The demo and presentation surface. `console.py` is still the bench tool for
poking at a board; this is what goes on the projector.

### Install, once

```powershell
python -m pip install -r host\requirements.txt
```

That needs the internet **once**. Running does not: the dashboard serves
everything from `host\static\` with no CDN, no web fonts and no build step,
because the interview room may be offline.

### Run

```powershell
# real hardware
python host\server.py --junction COM5 --car COM4

# no hardware at all -- built-in fake junction and car
python host\server.py --demo

# record a session while demoing on real boards
python host\server.py --junction COM5 --car COM4 --record session.jsonl

# play that session back -- the backup demo if hardware misbehaves
python host\server.py --replay session.jsonl

# also record history from the course MQTT broker (needs internet)
python host\server.py --junction COM5 --car COM4 --mqtt

# test the whole MQTT chain with no hardware: the fake boards publish to the
# simulation topics, and the server records them into history-sim.db
python host\server.py --demo --mqtt
```

**History and `--mqtt`.** Without `--mqtt` the server never touches the
network. With it, the server subscribes to the boards' MQTT telemetry and
saves every message to `host\data\`, which git ignores:

- `history-real.db` from `cs4447/glosa/...`, the real boards
- `history-sim.db` from `cs4447/glosa-simulation/...`, simulated boards (Wokwi,
  and `--demo --mqtt`)

Plain `--demo` stays offline. `--demo --mqtt` makes the fake boards publish to
`cs4447/glosa-simulation/...` only, never the real topics, and their heartbeat
then reports WiFi and MQTT as up, like a real board online.

The two files never mix. Saved history can be viewed without `--mqtt`, so
history recorded at home can still be shown in an offline room. Delete a file
to start it fresh. `python host\test_history.py` checks the history maths
with the fake boards, no hardware or network needed.

**Giving a teammate your history.** History is not in git. It only exists on
the laptop that ran the server with `--mqtt`, in one file:
`host\data\history-real.db`. To give someone a copy, e.g. after Sunday's
test so all three of us can show it in the interview:

1. Stop the server: click into the terminal where `python host\server.py ...`
   is running and press **Ctrl+C**. This makes it finish writing everything
   into the `.db` file.
2. Send `host\data\history-real.db` (WhatsApp, Drive). If a file ending in
   `-wal` is still sitting next to it, the server did not stop cleanly; send
   that one too.
3. The teammate stops their own server, then puts the file(s) in the
   `host\data\` folder inside their copy of the repo. Their History tab
   then shows that recording.

For the course's own cloud dashboards, see
[Course Grafana](#course-grafana-open-question) below.

It prints the URL to open. Default `http://localhost:8000/`; `--port` changes
it. Ports auto-detect if you omit `--junction`/`--car`, but the two boards are
identical CH340 bridges with nothing to tell them apart, so it guesses and
says which guess it made &mdash; check it, or pass them explicitly.

**You can run the dashboard and `console.py` at the same time, but not on the
same port.** Windows gives one process exclusive access, so the second one
fails to open it.

### Using it

Three tabs, top-left.

**Junction** (default) is the map and one number. The crossroads fills the
screen, oriented like the boards on the desk: north up, east right, south
down, west left. Four three-lamp signal heads, one per approach, each placed
where a driver on that approach would see it, plus a two-lamp pedestrian head
by the crossing. When someone presses the crossing button, "Crossing
requested" appears beside it until the walk light turns green: the visible end
of the button interrupt. Arms not in the rotation are dimmed.

Our car drives up the south road towards the stop line, drawn where a driver
following the speed advice would be: at a steady 30 km/h it reaches the line
just as south turns green, then pulls away. The next car noses in from the
bottom edge, behind the buttons, as soon as the countdown starts, with its real distance beside it
(e.g. 248 m), and drives up to the line. A real unit would get that distance from GPS and a map; the map is
standing in for it. If the junction stretches a red (a pedestrian crossing),
the car stops short and waits, like a real driver. While the car is still
learning (no countdown yet) it waits stopped at the line.

In the corner below the east road, one card: the countdown to south green, a
small lamp showing the south light with where the countdown comes from
(**Told by the junction** or **Learned by the car**), and one line of advice:
the speed that arrives on green ("Ease to 31 km/h to arrive on green"), or
**Expect to stop**, **Hold your speed**, **Green before you arrive, keep your
speed**, **Wait at the line** or **Go**. Nothing else. While south is green
the number counts down the green instead ("4.2 s of green left", from the
junction's own state message), and the next car starts as it turns red.

**The key demo moment:** with the junction broadcasting, a blue line runs from
the **Junction controller** box on the corner to the car, labelled
"Broadcasting timing to the car", with dots travelling along it from the
junction to the car. The card says Told by the junction. Press
**Broadcast** and the line fades out, the card flips to Learned by the car
&mdash; and the countdown barely moves, because the car has been learning the
whole time it was being told the answer.

Four buttons in a floating dock over the bottom of the map: Start/Stop, Broadcast, Load, Reset car. Each
shows the junction's real state, not what was last asked for, and confirms
quietly when the board acks.

Two dots top-right are the boards' connection: green is fine, red means no
serial or no heartbeat for 3 s. Hover for the detail, including "WiFi not set
up" when a board has no SSID in menuconfig.

**Engineering** is four cards. Timing is the wide one: missed deadlines and
the average, longest period and longest control step in ms, then the period
chart with the 11 ms deadline drawn and a log-scaled histogram. Beside it,
Resources (the task table from **Task stats**, the `rt` command). Below,
Controls (every command as labelled rows, including the green-time sliders)
next to a wide Log (filterable, hiding heartbeats and the 5 Hz prediction
stream unless you ask for them).

**History** is what the server recorded over MQTT (`--mqtt`), laid out like
the Timing card. Four figures across the top, each with an (i) that explains
it and gives the detail behind it on hover:

- **Countdown error, average:** seconds off at each South green, split into
  the car's own learned guess and what the junction broadcast.
- **Missed deadlines:** 10 ms control loops that ran over 11 ms, with the
  slowest loop and how long the stress test (load) was on.
- **Connection drops:** times a board reported losing WiFi or the broker, and
  the longest outage.
- **Car's confidence:** how sure it is now and the cycle it learned, or "Told"
  while the junction is broadcasting.

Below them one main chart, **Countdown accuracy** (a dot per South green,
"early" above the line, "late" below), and a **Timeline** on the same time
axis: each board's link, broadcast, stress test, missed minutes and the car's
confidence, so a WiFi drop lines up with anything else that happened then.

Along the top: **Real / Simulation** picks `history-real.db` or
`history-sim.db` (Real by default, never mixed), and **This run** (the
default, fitted to the latest recording) / 15m / 1h / 6h / All picks the
range. Hover, or focus the charts and use the arrow keys, to read every row's
value at one moment: the readout lists the rows under their own names, in the
same order, each with a swatch of its mark, and the crosshair puts a marker on
every row so each line can be matched to its row. It refreshes every 5 s while open, and works offline on
saved history.

### If it does not work

| Symptom | Cause |
| --- | --- |
| Page loads but no data, badges red | Nothing on the serial ports. Check `--junction`/`--car`, and close `console.py` or `idf.py monitor` first. |
| `ModuleNotFoundError: fastapi` | `pip install -r host\requirements.txt` not run. |
| Page loads, everything stays blank in `--demo` | A WebSocket problem. `websockets` must be installed &mdash; it is in `requirements.txt`, but uvicorn does not pull it in by itself. |
| Buttons do nothing in `--replay` | Correct: a recording cannot respond. They come back acked `err:"replay"`. |
| Card never says "Told by the junction" | Boards on different WiFi channels, or `broadcast off`. See the channel constraint above. |

## How to flash and test

### 0. Prerequisites, once per machine

ESP-IDF **v6.1**, target `esp32`. On this machine it is already installed at
`C:\esp\v6.1\esp-idf` with its tools in `C:\Espressif\tools`.

Open a terminal and activate it:

```powershell
# Windows PowerShell
& "C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1"
idf.py --version        # should print ESP-IDF v6.1
```

```bash
# macOS / Linux
. $HOME/esp/v6.1/esp-idf/export.sh
```

> **The first build of each board needs an internet connection.** In IDF v6.1
> neither cJSON nor esp-mqtt ships inside the framework any more; both are
> managed components and `idf.py build` downloads them into
> `managed_components/` on the first run. `dependencies.lock` is committed so
> all three of us get the same versions.

### 1. Which board is on which port

| Board | Port (this machine) | Project directory |
| --- | --- | --- |
| Car | **COM4** | `car/` |
| Junction (traffic lights) | **COM5** | `junction/` |

Check before flashing, because Windows can renumber these if the boards are
plugged into different USB sockets:

```powershell
[System.IO.Ports.SerialPort]::GetPortNames()
```

If you are not sure which is which, flash one and watch the first log line:
each board prints its own name (`CS4447 traffic-glosa junction starting` or
`... car starting`).

### 2. Flash the junction

```powershell
cd junction
idf.py -p COM5 flash monitor
```

Expected startup log (`Ctrl+]` to leave the monitor):

```
I (xxx) junction: CS4447 traffic-glosa junction starting
I (xxx) buzzer: buzzer on GPIO15 at 2000 Hz
I (xxx) pedestrian: crossing button on GPIO34, handler prio 8 core 1
I (xxx) load: load hog ready (off), prio 1 core 1
W (xxx) mqtt_link: WiFi not set up: run idf.py menuconfig, open CS4447 traffic-glosa > WiFi, set the SSID and password. Running offline; lights and ESP-NOW are unaffected.
I (xxx) espnow_tx: broadcasting phase at 5 Hz on channel 1, prio 4 core 0
I (xxx) comms: host link up on UART0 at 115200 baud, dev=junction, prio 5 core 0
I (xxx) rtstats: reporting task up, prio 2 core 0
I (xxx) junction: all tasks created; send {"t":"cmd","id":1,"cmd":"start"}
```

The junction comes up **held in all-red on purpose** — nothing moves until you
send `start`. A `{"t":"hb",...}` line every second and a `{"t":"stats",...}`
line every second mean the board is alive.

### 3. Test the junction from the serial monitor

`idf.py monitor` passes what you type straight through, so you can drive the
board by hand. Every line must be one complete JSON object followed by Enter.
Every command gets an `ack` with the same `id`.

Start with the lamp test — it is the fastest way to find a miswired LED:

```json
{"t":"cmd","id":1,"cmd":"lamp_test"}
```

Lights all 14 lamps in turn for 300 ms each, in this order: N red/amber/green,
E, S, W, then pedestrian red and green, then a short buzzer chirp. It stops
the junction first and takes about 4.8 s. Watch for any lamp that stays dark.

Then run the junction:

| What to try | Command |
| --- | --- |
| Start cycling (begins at North green) | `{"t":"cmd","id":2,"cmd":"start"}` |
| Stop, all red | `{"t":"cmd","id":3,"cmd":"stop"}` |
| South green 8 s (takes effect next South green) | `{"t":"cmd","id":4,"cmd":"set_timing","approach":"S","green_ms":8000}` |
| Only N and E active (South never goes green) | `{"t":"cmd","id":5,"cmd":"set_approaches","n":2}` |
| Back to all four | `{"t":"cmd","id":6,"cmd":"set_approaches","n":4}` |
| Rush mode (North green 10 s) | `{"t":"cmd","id":7,"cmd":"mode","mode":"rush"}` |
| Normal mode | `{"t":"cmd","id":8,"cmd":"mode","mode":"normal"}` |
| Load hog on — the real-time test | `{"t":"cmd","id":9,"cmd":"load","load":"on"}` |
| Load hog off | `{"t":"cmd","id":10,"cmd":"load","load":"off"}` |
| Timing stats now | `{"t":"cmd","id":11,"cmd":"stats"}` |
| Per-task CPU and stack | `{"t":"cmd","id":12,"cmd":"rt"}` |

A rejected command is acked too, so you can check the validation:
`{"t":"cmd","id":13,"cmd":"set_timing","approach":"S","green_ms":60000}`
should come back `{"t":"ack",...,"ok":false,"err":"range"}` (the limit is
2000–30000 ms), and an unknown command gives `"err":"unknown"`.

**Checks worth making:**

1. **Cycle order and timing.** With four approaches the order is
   N → E → S → W and one full cycle is 40 s (5 s green + 3 s amber + 2 s
   all-red each). Every amber is followed by 2 s with everything red.
2. **Pedestrian button.** Press it mid-green. The crossing should run *after*
   the current amber and all-red: all vehicle lamps red, pedestrian green for
   6 s with the buzzer beeping about twice a second, then 2 s all-red, then the
   next approach. Press it five times — you should still get exactly one
   crossing.
3. **The real-time evidence.** Note `period_us` and `misses` from a `stats`
   line, send `load on`, and watch the next few `stats` lines. The period
   min/avg/max should not change and `misses` should stay at 0, while `rt`
   shows the `load` task eating the rest of core 1. That is the whole
   priority argument, demonstrated.
4. **Host independence.** Close the monitor, unplug the USB cable, wait, plug
   it back in and reopen. The lights must keep cycling throughout and pick the
   telemetry back up when you return.
5. **The timing probe.** IO2 (the onboard LED) toggles once per 10 ms tick, so
   it is a 50 Hz square wave on a scope if the loop is holding its deadline.

### 4. Flash the car

```powershell
cd car
idf.py -p COM4 flash monitor
```

The car prints a `{"t":"pred",...}` line every 200 ms. The two numbers in
`raw` are the live ADC readings: `raw[0]` is the sensor beside **South red**,
`raw[1]` the one beside **South green**.

**Checks worth making, in order:**

1. **Both sensors respond at all.** Cover each LDR with a finger and watch the
   matching `raw` value move. More light = higher reading. If a value never
   moves, that sensor's divider is miswired — fix it before anything else,
   because every other check depends on it.
2. **The thresholds calibrate themselves.** There is nothing to set. Each
   channel watches its own min and max and puts the threshold in the middle,
   so it needs to see each lamp lit and dark at least once before it can
   decide anything. Expect `conf` to be 0 and `eta_green_ms` to be `null` for
   the first couple of cycles — that is correct, not a fault.
3. **It learns the cycle.** With the junction running a normal 4-approach
   cycle, within about three cycles you should see `cycles` climbing,
   `cycle_ms` settle near 40000, `eta_green_ms` counting down, and `conf`
   rising. `light` should read `GREEN` while South is green, `RED` while South
   is red, and briefly `AMBER` in between — the car has no amber sensor, it
   infers it from both lamps being dark.
4. **The indicator.** The red LED is on while South is red. The green LED
   blinks faster as the predicted green approaches and goes solid during
   green. The buzzer beeps in the last 3 s.
5. **Reset.** Press the reset button on IO27. The log prints
   `reset button: clearing the learned model`, and `cycles`, `conf` and
   `cycle_ms` all go back to zero and start climbing again.
6. **The honest-unknown case.** Send the junction
   `{"t":"cmd","id":5,"cmd":"set_approaches","n":2}` so South never goes
   green. Within a couple of minutes the car should report `light:"RED"`,
   `eta_green_ms:null` and a low `conf` rather than counting down to a green
   that is never coming.

Car commands: `start`, `stop`, `reset_model`, `stats`, `rt` — e.g.
`{"t":"cmd","id":1,"cmd":"reset_model"}`. `stop` darkens the indicator but
deliberately keeps sensing and learning, so `start` answers immediately
instead of needing three more cycles.

### 5. Test connected mode (ESP-NOW)

This is the demo that shows the whole idea: the car prefers the junction's
broadcast when there is one, and falls back on what it learned when there
isn't.

With both boards running and the car's model warmed up (`cycles` ≥ 2):

| Step | Do this | Expect |
| --- | --- | --- |
| 1 | Watch the car's `pred` lines | `src` reads `broadcast`, `conf` 100% |
| 2 | On the junction, `b off` | Junction logs `broadcast OFF`; within 1 s the car's `src` flips to `learned` and `conf` drops to whatever the model has earned |
| 3 | On the junction, `b on` | `src` goes back to `broadcast` within 200 ms |

The countdown should barely move across either switch. That is the point —
and it only works because the car keeps learning the whole time it is being
told the answer, so the model is already warm when the broadcast stops.

> **The channel constraint — the one thing that will silently break this.**
> ESP-NOW only reaches peers on the **same WiFi channel**.
>
> - **With no WiFi credentials set** (the default, and how the demo runs) both
>   boards are pinned to `CONFIG_GLOSA_ESPNOW_CHANNEL` (default 1) and it just
>   works with no access point at all.
> - **Once you set WiFi credentials**, the channel becomes whatever the access
>   point chose. So **both boards must join the same AP**, or ESP-NOW goes
>   quiet with no error anywhere — the junction keeps broadcasting happily into
>   a channel the car is not listening on. If connected mode stops working
>   right after someone configures WiFi, this is why.
>
> Check with `rt`/the startup log: both boards print the channel they came up
> on (`listening for junction broadcasts on channel N`).

### 6. Set up WiFi and MQTT (optional)

Without this the boards run offline, which is fine for everything except the
MQTT telemetry. No SSID or password is ever committed, so each of us sets them
locally. They live in `sdkconfig`, which git ignores.

```
cd junction
idf.py menuconfig
```

Open **CS4447 traffic-glosa → WiFi**, set the SSID and password of the phone
hotspot (it must be 2.4 GHz), save, then flash. Do the same in `car/`. The
broker (`mqtt://alderaan.software-engineering.ie`) and team name (`glosa`) are
already the defaults under **MQTT** and the top of the menu.

- **Both boards must join the same hotspot**, or ESP-NOW stops working (see
  the channel constraint above).
- With no SSID set, each board prints this once at boot and carries on
  offline: `WiFi not set up: run idf.py menuconfig ...`. The heartbeat reports
  `"wifi_set":false`, so the dashboard can show "WiFi not set up".
- **If you built before this change**, your `sdkconfig` still holds the old
  defaults (team `team`, no broker, MQTT task not pinned to core 0). Delete
  `sdkconfig` in each board folder and rebuild, then set WiFi again.
- To check it is working, subscribe to `cs4447/glosa/#` on the broker with
  MQTT Explorer or `mosquitto_sub -h alderaan.software-engineering.ie -t 'cs4447/glosa/#' -v`.
  Each board publishes every line it sends over serial to
  `cs4447/glosa/<junction|car>/telemetry`.

#### Course Grafana (open question)

The spec says the course provides "an MQTT broker (mosquitto) with Grafana
dashboards on the ISE cloud server". Grafana is a website that draws stored
data as graphs over time, so it could show our telemetry in the cloud for
free, and the cloud reporting is credited under communication and innovation.

What we know (checked 11 Dec): Grafana 12.3 runs at
`http://alderaan.software-engineering.ie:3000`, the same server as the
broker. It needs a login, and there is no anonymous viewing.

What we do not know yet, and must ask the lecturer:

1. **A login** for that Grafana.
2. **Whether it saves our topics** (`cs4447/glosa/#`). The broker itself keeps
   no history, it only passes messages on, so something on their server has
   to store our messages before Grafana can graph them.

If both answers are yes, the boards need no change: they already publish to
the broker. Our own History tab (`server.py --mqtt`) works either way.

### 7. Things that may bite you on first power-up

| Symptom | Likely cause |
| --- | --- |
| West red and amber dead | IO16/IO17 are only free on an **ESP32-WROOM** module; on a WROVER they are wired to PSRAM. Move those two lamps and change `junction/main/pins.h`. |
| Crossing button fires constantly | The 10 kΩ pull-up to 3V3 on IO34 is missing. IO34 is input-only with no internal pull-up, so that resistor is not optional. |
| A whole light head dead | Red and amber are active high (pin → 220 Ω → LED → GND); greens are active low (5 V → 220 Ω → LED → pin). A reversed LED shows nothing. |
| A green lamp is dark | Check its 220 Ω goes to the 5 V wire (FireBeetle VCC), its long leg is on the resistor and its **short** leg goes to the IO pin, not GND. |
| Car readings both stuck near 0 or 4095 | LDR divider the wrong way round. It is 3V3 → LDR → pin, pin → 10 kΩ → GND. |
| Car never learns | Room light reaching the LDRs. Each LDR needs a tube over it and its neighbouring LED. |
| No serial port, or garbage | CH340 driver missing; or the monitor baud is not 115200. |
| `src` never reads `broadcast` | Boards on different WiFi channels — see the channel constraint above. Also check `b on`. |
| Board resets when the buzzer sounds | Buzzer drawing too much from the 3V3 rail — power it from USB 5 V through a transistor, or accept a quieter one. |

Serial port names: `COM4`/`COM5` on Windows, `/dev/cu.usbserial-*` on macOS,
`/dev/ttyUSB*` on Linux.

### 8. Reading the serial stream

UART0 carries both the log and the protocol. The rule that makes that work:
**every protocol line starts with `{`**, and anything else is log output. So
you can read both in one monitor window, and the host software ignores
everything that is not JSON.

---

## Docs

- `docs/CODE_WALKTHROUGH.md` -- every module, the task that runs it, its
  priority and core and why, the data flow through each queue, and the
  questions we expect in the interview, with answers
- `docs/RESOURCES.md` -- the resource summary (tasks, priorities, stacks,
  flash/RAM, CPU per task) and how to capture the timing evidence
- `presentation/` -- the interview slides (`index.html`, exported to
  `glosa-slides.pdf`), the video, and `PRESENTING.md`, the run-through
  minute by minute

## Submission

```powershell
python tools\package_submission.py
```

Writes `dist\traffic-glosa-embedded.zip` (`common/`, `junction/`, `car/`,
`test/`, `docs/`) and `dist\traffic-glosa-host.zip` (`host/`, `docs/`), using
`git archive` on the last commit. So only committed files go in: no `sdkconfig`
(WiFi password), `build/`, `managed_components/` or recorded history can end
up in either zip. Commit first; it refuses to run with uncommitted changes.
Put the repository link (top of this file) in the Brightspace submission.
