"""
fake_device.py -- software stand-ins for the junction and car boards.

Used by `server.py --demo` so the dashboard works with no hardware at all, and
runnable on its own to print a stream of protocol lines:

    python host/fake_device.py junction
    python host/fake_device.py car

These deliberately mirror the real firmware rather than emitting plausible
noise: the junction runs the same state machine as junction/lights_fsm.c
(N -> E -> S -> W, 5 s green, 3 s amber, 2 s all-red, a 6 s crossing inserted
after an amber, rush mode, 2/3/4 approaches) and the car runs the same EWMA
learning model as car/predict_model.c, watching the junction's South lamp
through a simulated pair of LDRs.

That matters for two reasons. The demo shows the real behaviour -- the car
genuinely takes three cycles to learn and genuinely falls back when the
broadcast stops -- and if the dashboard looks right here but wrong on
hardware, the bug is in the dashboard.
"""

from __future__ import annotations

import argparse
import json
import random
import sys
import time
from typing import Any

APPROACHES = ("N", "E", "S", "W")

# Timings from junction/main/config.h.
GREEN_MS_DEFAULT = 5000
GREEN_MS_MIN = 2000
GREEN_MS_MAX = 30000
AMBER_MS = 3000
ALL_RED_MS = 2000
PED_GREEN_MS = 6000
RUSH_N_GREEN_MS = 10000

CONTROL_PERIOD_MS = 10
STATE_PERIOD_MS = 500
PRED_PERIOD_MS = 200
STATS_PERIOD_MS = 1000
HB_PERIOD_MS = 1000

# From car/main/config.h.
CYCLE_EWMA_NUM, CYCLE_EWMA_DEN = 1, 4
CYCLE_RESEED_PCT = 30
CONF_MIN_CYCLES = 2
CONF_FULL_CYCLES = 6
BROADCAST_FRESH_MS = 1000

# Heartbeat link fields. A fake board is "offline, WiFi not set up" unless
# the demo is publishing over MQTT (server.py --demo --mqtt), which sets these
# through DemoPair.set_network() so the heartbeat tells the truth.
OFFLINE = {"wifi_set": False, "wifi": False, "mqtt": False}


class FakeJunction:
    """The junction board: the state machine plus the protocol surface."""

    STOPPED, GREEN, AMBER, ALL_RED, PED_GREEN, PED_ALL_RED = range(6)

    def __init__(self) -> None:
        self.seq = 0
        self.t_ms = 0.0
        self.net = dict(OFFLINE)
        self.state = self.STOPPED
        self.served = 0
        self.elapsed = 0.0
        self.duration = 0.0
        self.green_ms = [GREEN_MS_DEFAULT] * 4
        self.n_active = 4
        self.rush = False
        self.running = False
        self.broadcast = True
        self.load = False
        self.ped_waiting = False

        self._since_state = STATE_PERIOD_MS
        self._since_stats = 0.0
        self._since_hb = 0.0
        self._last_sent: dict[str, Any] | None = None
        self._lamp_test_until = 0.0

    # -- the state machine, mirroring lights_fsm.c --------------------------

    def _green_duration(self, approach: int) -> int:
        if self.rush and approach == 0:
            return RUSH_N_GREEN_MS
        return self.green_ms[approach]

    def _next_active(self, approach: int) -> int:
        return (approach + 1) % self.n_active

    def _enter(self, state: int, duration: float) -> None:
        self.state = state
        self.duration = duration
        self.elapsed = 0.0

    def _enter_green(self, approach: int) -> None:
        self.served = approach
        self._enter(self.GREEN, self._green_duration(approach))

    def _advance(self) -> None:
        if self.state == self.GREEN:
            self._enter(self.AMBER, AMBER_MS)
        elif self.state == self.AMBER:
            self._enter(self.ALL_RED, ALL_RED_MS)
        elif self.state == self.ALL_RED:
            # The one decision point where a crossing is inserted.
            if self.ped_waiting:
                self.ped_waiting = False
                self._enter(self.PED_GREEN, PED_GREEN_MS)
            else:
                self._enter_green(self._next_active(self.served))
        elif self.state == self.PED_GREEN:
            self._enter(self.PED_ALL_RED, ALL_RED_MS)
        elif self.state == self.PED_ALL_RED:
            self._enter_green(self._next_active(self.served))

    def tick(self, dt_ms: float) -> None:
        self.t_ms += dt_ms
        self._since_state += dt_ms
        self._since_stats += dt_ms
        self._since_hb += dt_ms

        if not self.running or self.state == self.STOPPED:
            return
        if self.t_ms < self._lamp_test_until:
            return                      # the lamp test holds the machine

        self.elapsed += dt_ms
        while self.duration > 0 and self.elapsed >= self.duration:
            self.elapsed -= self.duration
            self._advance()

    # -- outputs -----------------------------------------------------------

    def lamp(self, approach: int) -> str:
        if self.state == self.GREEN and approach == self.served:
            return "GREEN"
        if self.state == self.AMBER and approach == self.served:
            return "AMBER"
        return "RED"

    @property
    def ped(self) -> str:
        return "GREEN" if self.state == self.PED_GREEN else "RED"

    def green_in_ms(self) -> list[int]:
        """Time until each approach's next green, as espnow_phase_t carries."""
        out = [-1, -1, -1, -1]
        if not self.running or self.state == self.STOPPED:
            return out

        acc = max(0.0, self.duration - self.elapsed)
        ped_extra = (PED_GREEN_MS + ALL_RED_MS) if self.ped_waiting else 0

        if self.state == self.GREEN:
            acc += AMBER_MS + ALL_RED_MS + ped_extra
        elif self.state == self.AMBER:
            acc += ALL_RED_MS + ped_extra
        elif self.state == self.ALL_RED:
            acc += ped_extra
        elif self.state == self.PED_GREEN:
            acc += ALL_RED_MS
        elif self.state == self.PED_ALL_RED:
            pass

        a = self._next_active(self.served)
        for _ in range(self.n_active):
            out[a] = int(acc)
            acc += self._green_duration(a) + AMBER_MS + ALL_RED_MS
            a = self._next_active(a)

        if self.state == self.GREEN:
            out[self.served] = 0
        return out

    # -- protocol ----------------------------------------------------------

    def _next_seq(self) -> int:
        self.seq += 1
        return self.seq

    def _state_msg(self) -> dict[str, Any]:
        return {
            "t": "state", "dev": "junction", "seq": self._next_seq(),
            "ms": int(self.t_ms),
            "approach": APPROACHES[self.served],
            "light": self.lamp(self.served),
            "remaining_ms": int(max(0.0, self.duration - self.elapsed)),
            "ped": self.ped,
            "ped_waiting": self.ped_waiting,
            "n_active": self.n_active,
            "mode": "rush" if self.rush else "normal",
            "running": self.running,
            "broadcast": self.broadcast,
            "load": self.load,
            "green_ms": list(self.green_ms),
        }

    def _visible_key(self, m: dict[str, Any]) -> tuple:
        return (m["approach"], m["light"], m["ped"], m["ped_waiting"],
                m["n_active"], m["mode"], m["running"], m["broadcast"],
                m["load"], tuple(m["green_ms"]))

    def drain(self) -> list[dict[str, Any]]:
        """Messages due now, matching the real board's cadence."""
        out: list[dict[str, Any]] = []

        msg = self._state_msg()
        changed = (self._last_sent is None or
                   self._visible_key(msg) != self._visible_key(self._last_sent))
        if changed or self._since_state >= STATE_PERIOD_MS:
            self._since_state = 0.0
            self._last_sent = msg
            out.append(msg)

        if self._since_stats >= STATS_PERIOD_MS:
            self._since_stats = 0.0
            out.append(self._stats_msg())

        if self._since_hb >= HB_PERIOD_MS:
            self._since_hb = 0.0
            out.append({"t": "hb", "dev": "junction", "seq": self._next_seq(),
                        "ms": int(self.t_ms), **self.net,
                        "heap": 181000 + random.randint(-900, 900)})
        return out

    def _stats_msg(self) -> dict[str, Any]:
        """Timing that looks like the real loop: tight, and unmoved by load.

        The load hog must NOT change these numbers -- that is the whole point
        of the real-time argument, and a demo that showed it degrading would
        teach the audience the wrong thing.
        """
        jitter = random.randint(0, 60)
        return {
            "t": "stats", "dev": "junction", "seq": self._next_seq(),
            "ms": int(self.t_ms),
            "period_us": {"min": 9960 - jitter // 2, "avg": 10000,
                          "max": 10030 + jitter},
            "exec_us": {"max": 34 + random.randint(0, 12)},
            "misses": 0, "drops": 0, "load": self.load,
            "hist": [0, 2, 5200 + random.randint(0, 40), 6, 1, 0, 0, 0],
        }

    def rt_msg(self) -> dict[str, Any]:
        idle1 = 2.0 if self.load else 96.0
        return {
            "t": "rt", "dev": "junction", "seq": self._next_seq(),
            "ms": int(self.t_ms),
            "tasks": [
                {"name": "lights", "prio": 10, "core": 1, "cpu": 0.4, "stack_free": 1820},
                {"name": "pedestrian", "prio": 8, "core": 1, "cpu": 0.0, "stack_free": 1500},
                {"name": "comms_rx", "prio": 5, "core": 0, "cpu": 0.3, "stack_free": 2900},
                {"name": "comms_tx", "prio": 5, "core": 0, "cpu": 0.5, "stack_free": 2800},
                {"name": "espnow_tx", "prio": 4, "core": 0, "cpu": 0.2, "stack_free": 2100},
                {"name": "rtstats", "prio": 2, "core": 0, "cpu": 0.2, "stack_free": 3100},
                {"name": "load", "prio": 1, "core": 1,
                 "cpu": 97.0 if self.load else 0.0, "stack_free": 700},
                {"name": "IDLE0", "prio": 0, "core": 0, "cpu": 97.5, "stack_free": 1100},
                {"name": "IDLE1", "prio": 0, "core": 1, "cpu": idle1, "stack_free": 1100},
            ],
        }

    def command(self, msg: dict[str, Any]) -> list[dict[str, Any]]:
        """Apply a command and return the ack (plus any extra message)."""
        cmd = msg.get("cmd")
        cid = msg.get("id", 0)
        extra: list[dict[str, Any]] = []
        ok, err = True, None

        if cmd == "start":
            self.running = True
            self.ped_waiting = False
            self._enter_green(0)
        elif cmd == "stop":
            self.running = False
            self.ped_waiting = False
            self._enter(self.STOPPED, 0)
        elif cmd == "set_timing":
            try:
                a = APPROACHES.index(msg.get("approach", ""))
            except ValueError:
                ok, err = False, "range"
            else:
                g = msg.get("green_ms", 0)
                if not isinstance(g, int) or not GREEN_MS_MIN <= g <= GREEN_MS_MAX:
                    ok, err = False, "range"
                else:
                    self.green_ms[a] = g
        elif cmd == "set_approaches":
            n = msg.get("n")
            if n in (2, 3, 4):
                self.n_active = n
            else:
                ok, err = False, "range"
        elif cmd == "mode":
            m = msg.get("mode")
            if m in ("normal", "rush"):
                self.rush = (m == "rush")
            else:
                ok, err = False, "range"
        elif cmd == "broadcast":
            v = msg.get("broadcast")
            if v in ("on", "off"):
                self.broadcast = (v == "on")
            else:
                ok, err = False, "range"
        elif cmd == "load":
            v = msg.get("load")
            if v in ("on", "off"):
                self.load = (v == "on")
            else:
                ok, err = False, "range"
        elif cmd == "stats":
            extra.append(self._stats_msg())
        elif cmd == "rt":
            extra.append(self.rt_msg())
        elif cmd == "lamp_test":
            # Stops the junction and holds the lamps, as the real one does.
            self.running = False
            self._enter(self.STOPPED, 0)
            self._lamp_test_until = self.t_ms + (1500 if msg.get("approach") else 4800)
        elif cmd == "pin_dump":
            pass                        # prints on the device; nothing to show
        else:
            ok, err = False, "unknown"

        ack: dict[str, Any] = {"t": "ack", "dev": "junction",
                               "seq": self._next_seq(), "ms": int(self.t_ms),
                               "id": cid, "ok": ok}
        if not ok:
            ack["err"] = err
        return [ack] + extra

    def press_button(self) -> None:
        """The crossing button, for the demo's scripted press."""
        if self.running and self.state not in (self.PED_GREEN, self.PED_ALL_RED):
            self.ped_waiting = True


class FakeCar:
    """The car board: simulated LDRs feeding the real learning model."""

    def __init__(self, junction: FakeJunction, watched: int = 2) -> None:
        self.j = junction
        self.watched = watched          # APP_S
        self.seq = 0
        self.net = dict(OFFLINE)
        self.t_ms = 0.0
        self.running = True

        # model state, mirroring predict_model.c
        self.have_green_on = False
        self.last_green_on = 0.0
        self.cycle_ms = 0.0
        self.dev_ms = 0.0
        self.cycles = 0
        self.suspect_multiple = 0

        # simulated sensors
        self.raw = [1800, 400]
        self.red_on = True
        self.green_on = False
        self.seen_red_edge = False

        self._since_pred = 0.0
        self._since_hb = 0.0
        self._since_stats = 0.0

    # -- sensing -----------------------------------------------------------

    def _sense(self) -> None:
        lamp = self.j.lamp(self.watched)
        green = (lamp == "GREEN")
        red = (lamp == "RED")

        # Readings with noise, and the ~780-count green rise Luca measured on
        # the bench after rewiring the greens to 5 V.
        self.raw = [
            (1850 if red else 420) + random.randint(-18, 18),
            (780 if green else 380) + random.randint(-14, 14),
        ]

        if green != self.green_on:
            self.green_on = green
            self._on_green_edge(green)
        if red != self.red_on:
            self.red_on = red
            self.seen_red_edge = True

    def _on_green_edge(self, on: bool) -> None:
        if not on:
            return
        t = self.t_ms
        if self.have_green_on:
            observed = t - self.last_green_on
            if observed >= 1000:
                if self.cycle_ms == 0:
                    self.cycle_ms, self.dev_ms, self.cycles = observed, 0.0, 1
                elif abs(observed - self.cycle_ms) > self.cycle_ms * CYCLE_RESEED_PCT / 100:
                    k = round(observed / self.cycle_ms)
                    clean = 2 <= k <= 4 and abs(observed - k * self.cycle_ms) <= self.cycle_ms * 0.15
                    if clean and self.suspect_multiple == 0:
                        self.suspect_multiple = 1      # assume a missed edge
                    else:
                        self.cycle_ms, self.dev_ms, self.cycles = observed, 0.0, 1
                        self.suspect_multiple = 0
                else:
                    self.dev_ms += (abs(observed - self.cycle_ms) - self.dev_ms) * CYCLE_EWMA_NUM / CYCLE_EWMA_DEN
                    self.cycle_ms += (observed - self.cycle_ms) * CYCLE_EWMA_NUM / CYCLE_EWMA_DEN
                    self.suspect_multiple = 0
                    self.cycles += 1
        self.last_green_on = t
        self.have_green_on = True

    @property
    def ready(self) -> bool:
        return self.cycles >= CONF_MIN_CYCLES and self.cycle_ms > 0

    def _confidence(self) -> float:
        if not self.ready:
            return 0.0
        span = CONF_FULL_CYCLES - CONF_MIN_CYCLES
        coverage = min(100.0, max(10.0, (self.cycles - CONF_MIN_CYCLES) * 100.0 / span))
        tolerance = self.cycle_ms / 4
        stability = 100.0
        if tolerance > 0 and self.dev_ms > 0:
            stability = max(0.0, 100.0 - self.dev_ms * 100.0 / tolerance)
        return coverage * stability / 10000.0

    # -- prediction --------------------------------------------------------

    def tick(self, dt_ms: float) -> None:
        self.t_ms += dt_ms
        self._since_pred += dt_ms
        self._since_hb += dt_ms
        self._since_stats += dt_ms
        self._sense()

    def _predict(self) -> tuple[str, int | None, float, str]:
        lamp = self.j.lamp(self.watched)
        if self.green_on:
            light = "GREEN"
        elif self.red_on or not self.seen_red_edge:
            light = "RED"
        else:
            light = "AMBER"

        # Connected mode: the junction is broadcasting, so use its own number.
        if self.j.broadcast and self.j.running:
            eta = self.j.green_in_ms()[self.watched]
            return light, (None if eta < 0 else eta), 1.0, "broadcast"

        if light == "GREEN":
            return light, 0, self._confidence(), "learned"
        if not self.ready:
            return light, None, 0.0, "learned"

        elapsed = self.t_ms - self.last_green_on
        if elapsed > self.cycle_ms * 2:
            return light, None, 0.0, "learned"
        return light, int(max(0.0, self.cycle_ms - elapsed)), self._confidence(), "learned"

    def drain(self) -> list[dict[str, Any]]:
        out: list[dict[str, Any]] = []
        if self._since_pred >= PRED_PERIOD_MS:
            self._since_pred = 0.0
            light, eta, conf, src = self._predict()
            self.seq += 1
            out.append({
                "t": "pred", "dev": "car", "seq": self.seq, "ms": int(self.t_ms),
                "watching": APPROACHES[self.watched], "light": light,
                "eta_green_ms": eta, "conf": round(conf, 2), "src": src,
                "cycles": self.cycles, "cycle_ms": int(self.cycle_ms),
                "raw": self.raw,
            })
        if self._since_stats >= STATS_PERIOD_MS:
            self._since_stats = 0.0
            self.seq += 1
            out.append({
                "t": "stats", "dev": "car", "seq": self.seq, "ms": int(self.t_ms),
                "period_us": {"min": 9970, "avg": 10000, "max": 10025 + random.randint(0, 40)},
                "exec_us": {"max": 120 + random.randint(0, 30)},
                "misses": 0, "drops": 0, "load": False,
                "hist": [0, 1, 5210 + random.randint(0, 30), 4, 0, 0, 0, 0],
            })
        if self._since_hb >= HB_PERIOD_MS:
            self._since_hb = 0.0
            self.seq += 1
            out.append({"t": "hb", "dev": "car", "seq": self.seq,
                        "ms": int(self.t_ms), **self.net,
                        "heap": 176000 + random.randint(-900, 900)})
        return out

    def command(self, msg: dict[str, Any]) -> list[dict[str, Any]]:
        cmd = msg.get("cmd")
        cid = msg.get("id", 0)
        extra: list[dict[str, Any]] = []
        ok, err = True, None

        if cmd == "start":
            self.running = True
        elif cmd == "stop":
            self.running = False
        elif cmd == "reset_model":
            self.have_green_on = False
            self.cycle_ms = 0.0
            self.dev_ms = 0.0
            self.cycles = 0
            self.suspect_multiple = 0
        elif cmd == "stats":
            self._since_stats = STATS_PERIOD_MS
        elif cmd == "rt":
            self.seq += 1
            extra.append({
                "t": "rt", "dev": "car", "seq": self.seq, "ms": int(self.t_ms),
                "tasks": [
                    {"name": "sensor", "prio": 10, "core": 1, "cpu": 1.1, "stack_free": 1900},
                    {"name": "predict", "prio": 6, "core": 1, "cpu": 0.3, "stack_free": 2300},
                    {"name": "indicator", "prio": 5, "core": 1, "cpu": 0.2, "stack_free": 1400},
                    {"name": "comms_rx", "prio": 5, "core": 0, "cpu": 0.3, "stack_free": 2900},
                    {"name": "comms_tx", "prio": 5, "core": 0, "cpu": 0.6, "stack_free": 2800},
                    {"name": "rtstats", "prio": 2, "core": 0, "cpu": 0.2, "stack_free": 3100},
                    {"name": "IDLE0", "prio": 0, "core": 0, "cpu": 97.0, "stack_free": 1100},
                    {"name": "IDLE1", "prio": 0, "core": 1, "cpu": 98.4, "stack_free": 1100},
                ],
            })
        else:
            ok, err = False, "unknown"

        ack: dict[str, Any] = {"t": "ack", "dev": "car", "seq": self.seq,
                               "ms": int(self.t_ms), "id": cid, "ok": ok}
        if not ok:
            ack["err"] = err
        return [ack] + extra


class DemoPair:
    """A junction and a car, advanced together on one clock.

    The car watches the junction object directly, which stands in for the two
    LDRs looking at the South lamps. That is the only shortcut taken: the
    learning, the confidence and the broadcast fallback are all the real
    algorithms.
    """

    def __init__(self, auto_start: bool = True, script: bool = True) -> None:
        self.junction = FakeJunction()
        self.car = FakeCar(self.junction)
        self.script = script
        self._next_press = 47_000.0      # a crossing, once the car has learned
        if auto_start:
            self.junction.command({"cmd": "start", "id": 0})

    def tick(self, dt_ms: float) -> list[tuple[str, dict[str, Any]]]:
        self.junction.tick(dt_ms)
        self.car.tick(dt_ms)

        # One scripted button press, far enough in that the car has learned
        # and the audience can see the countdown stretch.
        if self.script and self.junction.t_ms >= self._next_press:
            self._next_press += 120_000.0
            self.junction.press_button()

        out = [("junction", m) for m in self.junction.drain()]
        out += [("car", m) for m in self.car.drain()]
        return out

    def command(self, dev: str, msg: dict[str, Any]) -> list[tuple[str, dict[str, Any]]]:
        target = self.junction if dev == "junction" else self.car
        return [(dev, m) for m in target.command(msg)]

    def set_network(self, wifi_set: bool, wifi: bool, mqtt: bool) -> None:
        """What both fake boards report in their heartbeat."""
        net = {"wifi_set": wifi_set, "wifi": wifi, "mqtt": mqtt}
        self.junction.net = net
        self.car.net = net


def _standalone(dev: str) -> int:
    """Print protocol lines to stdout, like a board would."""
    pair = DemoPair()
    last = time.monotonic()
    try:
        while True:
            now = time.monotonic()
            dt = (now - last) * 1000.0
            last = now
            for channel, msg in pair.tick(dt):
                if channel == dev:
                    print(json.dumps(msg, separators=(",", ":")), flush=True)
            time.sleep(0.02)
    except KeyboardInterrupt:
        return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("device", choices=("junction", "car"))
    args = ap.parse_args()
    return _standalone(args.device)


if __name__ == "__main__":
    sys.exit(main())
