"""
history.py -- telemetry history in SQLite, and the data behind the History
tab's four graphs: prediction error, deadline misses, WiFi/MQTT state over
time, and the car's learning progress.

One HistoryStore per source. Real boards and simulated ones (demo mode,
Wokwi) are kept in two different files, host/data/history-real.db and
host/data/history-sim.db, so simulated data can never end up in a graph of
the real boards, not even through a query that forgets to filter.

Every telemetry message is stored as it arrived. The graphs are worked out
when they are asked for, so changing how a graph is computed never needs the
data to be recorded again.

WHEN DID A MESSAGE HAPPEN? Not necessarily when it arrived. After an outage a
board sends up to 64 buffered lines at once, and they must go back where
they belong on the timeline. Every message carries the board's own clock
(`ms`, milliseconds since boot), so each message is placed at

    ts = offset + ms / 1000

where `offset` is the smallest (arrival time - ms / 1000) seen since that
board booted: the message that arrived with the least delay. A buffered line
arrives late, so it never lowers the offset, and lands at the time it was
sent. A board reboot shows up as `ms` going backwards, which starts a new
offset.
"""

from __future__ import annotations

import json
import pathlib
import sqlite3
import threading
import time
from typing import Any

DATA_DIR = pathlib.Path(__file__).parent / "data"
SOURCES = ("real", "sim")

# A board whose `ms` jumps back by more than this has rebooted.
REBOOT_BACKSTEP_MS = 5000

# Prediction error: compare each South green with what the car predicted
# this long before it.
PRED_LEAD_MS = 10_000
PRED_MATCH_MS = 300          # how close a pred line must be to that moment

HB_GAP_S = 3.0               # DESIGN.md section 7: 3 s of silence = gone
MISS_BUCKET_S = 60           # deadline misses are counted per minute
LEARN_BUCKET_S = 5           # one learning point per 5 s is plenty to draw

SCHEMA = """
CREATE TABLE IF NOT EXISTS msg (
    id      INTEGER PRIMARY KEY,
    ts      REAL    NOT NULL,   -- when it happened (see the module docstring)
    recv_ts REAL    NOT NULL,   -- when it reached the laptop
    dev     TEXT    NOT NULL,   -- junction | car
    t       TEXT    NOT NULL,   -- message type: state, pred, stats, hb, ...
    boot    INTEGER NOT NULL,   -- counts up each time this board reboots
    ms      INTEGER,            -- the board's own clock
    body    TEXT    NOT NULL    -- the message exactly as received
);
CREATE INDEX IF NOT EXISTS msg_by_type_time ON msg (dev, t, ts);
"""


class HistoryStore:
    """One SQLite file. Thread-safe: the MQTT thread writes, the web server
    reads, and one lock serialises both."""

    def __init__(self, path: pathlib.Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        self.path = path
        self._db = sqlite3.connect(str(path), check_same_thread=False)
        self._db.execute("PRAGMA journal_mode=WAL")   # reads don't block writes
        self._db.executescript(SCHEMA)
        self._lock = threading.Lock()
        # Per board: the current boot number, its offset, the last `ms` seen.
        self._clock: dict[str, dict[str, float]] = {}
        for dev, boot in self._db.execute(
                "SELECT dev, MAX(boot) FROM msg GROUP BY dev"):
            # Every server start opens a NEW boot number. The laptop cannot
            # tell whether the board rebooted while it was off, and rows are
            # read back in (boot, ms) order, so reusing the old number would
            # interleave two runs whose clocks both start near 0. A board
            # that kept running is just split in two, which is harmless.
            self._clock[dev] = {"boot": boot + 1, "offset": float("inf"), "last_ms": -1}

    def close(self) -> None:
        with self._lock:
            self._db.close()

    # -- writing -------------------------------------------------------------

    def _place(self, dev: str, ms: int | None, recv_ts: float) -> tuple[float, int]:
        """Work out when a message happened, and which boot it belongs to."""
        clk = self._clock.setdefault(
            dev, {"boot": 0, "offset": float("inf"), "last_ms": -1})
        if ms is None:
            return recv_ts, int(clk["boot"])

        if clk["last_ms"] >= 0 and ms < clk["last_ms"] - REBOOT_BACKSTEP_MS:
            clk["boot"] += 1                      # the board restarted
            clk["offset"] = float("inf")
        clk["last_ms"] = ms
        clk["offset"] = min(clk["offset"], recv_ts - ms / 1000.0)
        return clk["offset"] + ms / 1000.0, int(clk["boot"])

    def add(self, dev: str, msg: dict[str, Any], recv_ts: float | None = None) -> None:
        t = msg.get("t")
        if dev not in ("junction", "car") or not isinstance(t, str):
            return
        recv_ts = time.time() if recv_ts is None else recv_ts
        ms = msg.get("ms") if isinstance(msg.get("ms"), int) else None
        with self._lock:
            ts, boot = self._place(dev, ms, recv_ts)
            self._db.execute(
                "INSERT INTO msg (ts, recv_ts, dev, t, boot, ms, body) "
                "VALUES (?, ?, ?, ?, ?, ?, ?)",
                (ts, recv_ts, dev, t, boot, ms,
                 json.dumps(msg, separators=(",", ":"))))
            self._db.commit()

    # -- reading -------------------------------------------------------------

    def _rows(self, dev: str, t: str, since: float) -> list[tuple[float, int, int, dict]]:
        with self._lock:
            rows = self._db.execute(
                "SELECT ts, boot, ms, body FROM msg "
                "WHERE dev = ? AND t = ? AND ts >= ? ORDER BY boot, ms, ts",
                (dev, t, since)).fetchall()
        return [(ts, boot, ms, json.loads(body)) for ts, boot, ms, body in rows]

    def count(self) -> int:
        with self._lock:
            return self._db.execute("SELECT COUNT(*) FROM msg").fetchone()[0]

    def series(self, since: float) -> dict[str, Any]:
        """Everything the History tab draws, for messages from `since` on."""
        preds = self._rows("car", "pred", since)
        return {
            "prediction_error": prediction_error(preds),
            "learning": learning(preds),
            "misses": {dev: misses(self._rows(dev, "stats", since))
                       for dev in ("junction", "car")},
            "links": {dev: links(self._rows(dev, "hb", since))
                      for dev in ("junction", "car")},
        }


# ------------------------------------------------------------- the series --
#
# Each takes rows of (ts, boot, ms, msg) in board-clock order and returns
# plain lists the browser can draw. They are separate functions so the unit
# tests can check each one on its own.

def prediction_error(preds: list[tuple[float, int, int, dict]]) -> list[dict[str, Any]]:
    """For every time the car saw South turn green: how far off was the
    countdown it showed 10 s earlier?

    Everything here uses the CAR's clock only (its `ms`), so network delay and
    buffering cannot distort the answer. error_ms > 0 means the car expected
    green later than it came; < 0 means earlier.
    """
    out: list[dict[str, Any]] = []
    prev_light: dict[int, str] = {}
    by_boot: dict[int, list[tuple[float, int, dict]]] = {}
    for ts, boot, ms, msg in preds:
        by_boot.setdefault(boot, []).append((ts, ms, msg))

    for boot, rows in by_boot.items():
        for i, (ts, ms, msg) in enumerate(rows):
            light = msg.get("light")
            was = prev_light.get(boot)
            prev_light[boot] = light
            if light != "GREEN" or was in (None, "GREEN"):
                continue                          # not the moment green came on

            # The pred line closest to 10 s before this green.
            target = ms - PRED_LEAD_MS
            best = None
            for _, ms2, msg2 in reversed(rows[:i]):
                if ms2 < target - PRED_MATCH_MS:
                    break
                if abs(ms2 - target) <= PRED_MATCH_MS and (
                        best is None or abs(ms2 - target) < abs(best[0] - target)):
                    best = (ms2, msg2)
            if best is None:
                continue
            p_ms, p = best
            eta = p.get("eta_green_ms")
            if not isinstance(eta, (int, float)) or p.get("light") == "GREEN":
                continue                          # no countdown was showing
            out.append({
                "ts": ts,
                "error_ms": int(p_ms + eta - ms),
                "src": p.get("src"),               # broadcast | learned
            })
    return out


def learning(preds: list[tuple[float, int, int, dict]]) -> list[dict[str, Any]]:
    """The car's confidence and learned cycle length, one point per 5 s."""
    out: list[dict[str, Any]] = []
    bucket = None
    for ts, _boot, _ms, msg in preds:
        b = int(ts // LEARN_BUCKET_S)
        point = {"ts": ts, "conf": msg.get("conf"), "cycle_ms": msg.get("cycle_ms"),
                 "cycles": msg.get("cycles"), "src": msg.get("src")}
        if b == bucket:
            out[-1] = point                       # keep the latest in the bucket
        else:
            out.append(point)
            bucket = b
    return out


def misses(stats: list[tuple[float, int, int, dict]]) -> list[dict[str, Any]]:
    """Deadline misses per minute, the worst period seen, and whether the load
    test was on. `misses` in a stats line is a running total since the last
    reset, so this takes the increase; a total that went DOWN was reset (or the
    board rebooted), and then the new total is all new misses."""
    out: dict[int, dict[str, Any]] = {}
    last: dict[int, int] = {}
    for ts, boot, _ms, msg in stats:
        total = msg.get("misses")
        if not isinstance(total, int):
            continue
        prev = last.get(boot)
        new = total if prev is None or total < prev else total - prev
        if prev is None:
            new = 0                                # first sight: no baseline yet
        last[boot] = total

        b = int(ts // MISS_BUCKET_S) * MISS_BUCKET_S
        row = out.setdefault(b, {"ts": b, "misses": 0, "max_period_us": 0, "load": False})
        row["misses"] += new
        period = (msg.get("period_us") or {}).get("max")
        if isinstance(period, int):
            row["max_period_us"] = max(row["max_period_us"], period)
        row["load"] = row["load"] or bool(msg.get("load"))
    return [out[k] for k in sorted(out)]


def links(hbs: list[tuple[float, int, int, dict]]) -> list[dict[str, Any]]:
    """The board's network state as spans of time:
    online (MQTT up), wifi (WiFi up, broker not), offline (no WiFi),
    not_set_up (no SSID configured), or no_data (no heartbeat for over 3 s,
    so the laptop has no idea)."""
    spans: list[dict[str, Any]] = []
    rows = sorted(hbs, key=lambda r: r[0])

    def push(state: str, start: float, end: float) -> None:
        if spans and spans[-1]["state"] == state and abs(spans[-1]["end"] - start) < 1e-6:
            spans[-1]["end"] = end
        else:
            spans.append({"state": state, "start": start, "end": end})

    for i, (ts, _boot, _ms, msg) in enumerate(rows):
        if msg.get("wifi_set") is False:
            state = "not_set_up"
        elif msg.get("mqtt"):
            state = "online"
        elif msg.get("wifi"):
            state = "wifi"
        else:
            state = "offline"
        nxt = rows[i + 1][0] if i + 1 < len(rows) else ts + 1.0
        if nxt - ts > HB_GAP_S:
            push(state, ts, ts + 1.0)
            push("no_data", ts + 1.0, nxt)
        else:
            push(state, ts, nxt)
    return spans


def open_stores() -> dict[str, HistoryStore]:
    """Both stores, created if missing. Reading them needs no network."""
    return {src: HistoryStore(DATA_DIR / f"history-{src}.db") for src in SOURCES}
