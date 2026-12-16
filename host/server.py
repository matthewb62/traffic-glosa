"""
server.py -- the dashboard server (docs/DESIGN.md section 11).

Bridges both boards' USB serial ports to a browser over one WebSocket, and
serves the single-page front end from host/static/.

    python host/server.py --junction COM5 --car COM4
    python host/server.py --demo
    python host/server.py --junction COM5 --car COM4 --record session.jsonl
    python host/server.py --replay session.jsonl
    python host/server.py --junction COM5 --car COM4 --mqtt
    python host/server.py --demo --mqtt

NO INTERNET IS NEEDED AT RUNTIME. Everything the page loads is served from
host/static/ -- no CDN, no web fonts, no build step -- because the interview
room may well be offline and a dashboard that needs the network to draw a
chart is a dashboard that fails in front of the examiners.

Design notes:

- Serial is read on one thread per board, because pyserial is blocking. Those
  threads never touch a WebSocket; they hand messages to the asyncio loop with
  call_soon_threadsafe, and one async task fans them out. That keeps all the
  socket work on the loop and all the blocking work off it.

- Unplugging a board is expected, not exceptional. A reader thread that loses
  its port retries for ever with a short backoff, and the dashboard shows the
  badge go red. The boards keep running regardless -- spec requirement 6.

- --record writes every inbound message as JSONL with a timestamp, and
  --replay plays one back at its original pace. That is our insurance: if the
  hardware misbehaves on the day we can still show a real session rather than
  a simulation.

- History (the History tab) is read from host/data/ and needs no network.
  Only --mqtt connects to the course broker, to record new history from the
  boards' MQTT telemetry. Real and simulated boards go to separate files.
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
from contextlib import asynccontextmanager
import json
import pathlib
import re
import sys
import threading
import time
from typing import Any

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    serial = None          # --demo and --replay do not need pyserial
    list_ports = None

try:
    import uvicorn
    from fastapi import FastAPI, WebSocket, WebSocketDisconnect
    from fastapi.responses import HTMLResponse
    from fastapi.staticfiles import StaticFiles
except ImportError:
    sys.exit(
        "FastAPI and uvicorn are not installed. Run:\n"
        "    python -m pip install -r host/requirements.txt"
    )

from glosa_proto import (  # noqa: E402  (after the dependency check, on purpose)
    LineAssembler, build_command, extract_json, validate_command,
)
from history import SOURCES, HistoryStore, open_stores  # noqa: E402

STATIC_DIR = pathlib.Path(__file__).parent / "static"
BAUD = 115200
HB_TIMEOUT_S = 3.0         # the host rule from DESIGN.md section 7
# Messages buffered per browser. ~30 arrive a second, so this is ~8 s: enough
# to ride out a hiccup, short enough that a slow tab drops old telemetry
# instead of showing the demo a minute late.
CLIENT_QUEUE_MAX = 256


# ----------------------------------------------------------------- the hub --

class Hub:
    """Fans messages out to every connected browser, and holds the latest
    state so a page that connects mid-demo fills in immediately."""

    def __init__(self) -> None:
        # One outgoing queue per browser, each drained by its own task, so a
        # slow or backgrounded tab can only ever fall behind on its own.
        self._clients: dict[WebSocket, asyncio.Queue[str]] = {}
        self._queue: asyncio.Queue[dict[str, Any]] = asyncio.Queue(maxsize=2000)
        self._loop: asyncio.AbstractEventLoop | None = None

        # Latest message of each type per device, replayed to a new browser.
        self.snapshot: dict[str, dict[str, Any]] = {}
        self.conn: dict[str, dict[str, Any]] = {
            "junction": {"serial": False, "wifi_set": None, "wifi": False, "mqtt": False, "hb_ms": None},
            "car": {"serial": False, "wifi_set": None, "wifi": False, "mqtt": False, "hb_ms": None},
        }
        self._last_hb: dict[str, float] = {}

    def bind_loop(self, loop: asyncio.AbstractEventLoop) -> None:
        self._loop = loop

    # -- producers ---------------------------------------------------------

    def publish(self, env: dict[str, Any]) -> None:
        """Thread-safe. Called from serial reader threads and demo tasks."""
        if self._loop is None:
            return
        self._loop.call_soon_threadsafe(self._enqueue, env)

    def _enqueue(self, env: dict[str, Any]) -> None:
        try:
            self._queue.put_nowait(env)
        except asyncio.QueueFull:
            # A browser that cannot keep up costs telemetry, never a board.
            pass

    def note_device_message(self, dev: str, msg: dict[str, Any]) -> None:
        t = msg.get("t")
        if isinstance(t, str):
            self.snapshot[f"{dev}:{t}"] = msg
        if t == "hb":
            self._last_hb[dev] = time.monotonic()
            # None from firmware older than wifi_set: unknown, not "not set up".
            self.conn[dev]["wifi_set"] = msg.get("wifi_set")
            self.conn[dev]["wifi"] = bool(msg.get("wifi"))
            self.conn[dev]["mqtt"] = bool(msg.get("mqtt"))
        self.publish({"ch": dev, "msg": msg})

    def set_serial(self, dev: str, up: bool) -> None:
        if self.conn[dev]["serial"] != up:
            self.conn[dev]["serial"] = up
            if not up:
                self._last_hb.pop(dev, None)
            self.publish({"ch": "conn", "conn": self.conn})

    def tick_conn(self) -> None:
        """Refresh heartbeat ages so the badge can go red after 3 s."""
        now = time.monotonic()
        for dev in ("junction", "car"):
            last = self._last_hb.get(dev)
            self.conn[dev]["hb_ms"] = None if last is None else int((now - last) * 1000)
            self.conn[dev]["stale"] = (last is None or (now - last) > HB_TIMEOUT_S)
        self.publish({"ch": "conn", "conn": self.conn})

    # -- consumers ---------------------------------------------------------

    async def add(self, ws: WebSocket) -> None:
        # Catch the new page up on everything we already know.
        await ws.send_text(json.dumps({"ch": "hello", "conn": self.conn,
                                       "snapshot": self.snapshot}))
        q: asyncio.Queue[str] = asyncio.Queue(maxsize=CLIENT_QUEUE_MAX)
        self._clients[ws] = q
        asyncio.create_task(self._send_to(ws, q))

    def remove(self, ws: WebSocket) -> None:
        self._clients.pop(ws, None)

    async def _send_to(self, ws: WebSocket, q: asyncio.Queue[str]) -> None:
        """Drain one browser's queue. Only this browser ever waits on it."""
        try:
            while ws in self._clients:
                await ws.send_text(await q.get())
        except Exception:
            self.remove(ws)

    async def pump(self) -> None:
        """Fan each message out without waiting on any browser.

        This used to await every browser's send in turn, so one slow tab --
        a backgrounded one, say -- held up the whole hub. The central queue
        then filled to its 2000 limit and every browser saw the boards over a
        minute late. Now a browser that falls behind loses its OLDEST
        messages, which is the right trade for live telemetry: the newest
        state is the one worth showing.
        """
        while True:
            env = await self._queue.get()
            if not self._clients:
                continue
            text = json.dumps(env)
            for q in list(self._clients.values()):
                if q.full():
                    q.get_nowait()
                q.put_nowait(text)


# -------------------------------------------------------------- recording --

class Recorder:
    """Append every inbound message as JSONL, for --replay later."""

    def __init__(self, path: pathlib.Path) -> None:
        self._fh = path.open("w", encoding="utf-8", newline="\n")
        self._t0 = time.monotonic()
        self._lock = threading.Lock()
        print(f"  recording to {path}", flush=True)

    def write(self, dev: str, msg: dict[str, Any]) -> None:
        row = {"at_ms": int((time.monotonic() - self._t0) * 1000),
               "dev": dev, "msg": msg}
        with self._lock:
            self._fh.write(json.dumps(row, separators=(",", ":")) + "\n")
            self._fh.flush()

    def close(self) -> None:
        with contextlib.suppress(Exception):
            self._fh.close()


# ------------------------------------------------------------ serial link --

class SerialLink:
    """One board, on one thread, reconnecting for ever."""

    def __init__(self, dev: str, port: str, hub: Hub,
                 recorder: Recorder | None) -> None:
        self.dev = dev
        self.port = port
        self.hub = hub
        self.recorder = recorder
        self._ser: serial.Serial | None = None
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True,
                                        name=f"serial-{dev}")

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()

    def send(self, line: str) -> bool:
        with self._lock:
            if self._ser is None:
                return False
            try:
                self._ser.write((line + "\n").encode("utf-8"))
                self._ser.flush()
                return True
            except Exception:
                return False

    def _run(self) -> None:
        assembler = LineAssembler()
        while not self._stop.is_set():
            try:
                ser = serial.Serial(self.port, BAUD, timeout=0.1)
            except Exception as exc:
                self.hub.set_serial(self.dev, False)
                self.hub.publish({"ch": "log", "dev": self.dev,
                                  "text": f"{self.port}: {exc}"})
                # Retry rather than give up: a board gets unplugged and
                # replugged on purpose during the demo.
                self._stop.wait(2.0)
                continue

            with self._lock:
                self._ser = ser
            self.hub.set_serial(self.dev, True)
            self.hub.publish({"ch": "log", "dev": self.dev,
                              "text": f"{self.port} open at {BAUD}"})

            try:
                while not self._stop.is_set():
                    chunk = ser.read(ser.in_waiting or 1)
                    if not chunk:
                        continue
                    for line in assembler.feed(chunk):
                        msg = extract_json(line)
                        if msg is None:
                            self.hub.publish({"ch": "log", "dev": self.dev,
                                              "text": line})
                        else:
                            self.hub.note_device_message(self.dev, msg)
                            if self.recorder:
                                self.recorder.write(self.dev, msg)
            except Exception as exc:
                self.hub.publish({"ch": "log", "dev": self.dev,
                                  "text": f"{self.port} lost: {exc}"})
            finally:
                with self._lock:
                    self._ser = None
                self.hub.set_serial(self.dev, False)
                with contextlib.suppress(Exception):
                    ser.close()


# ------------------------------------------------------------------- modes --

class Backend:
    """What the dashboard is talking to: real boards, fakes, or a recording."""

    def __init__(self, hub: Hub) -> None:
        self.hub = hub

    def send(self, dev: str, line: str) -> bool:
        raise NotImplementedError

    async def run(self) -> None:
        while True:
            await asyncio.sleep(3600)

    def stop(self) -> None:
        pass


class SerialBackend(Backend):
    def __init__(self, hub: Hub, ports: dict[str, str],
                 recorder: Recorder | None) -> None:
        super().__init__(hub)
        self.links = {dev: SerialLink(dev, port, hub, recorder)
                      for dev, port in ports.items()}
        for link in self.links.values():
            link.start()

    def send(self, dev: str, line: str) -> bool:
        link = self.links.get(dev)
        return bool(link and link.send(line))

    def stop(self) -> None:
        for link in self.links.values():
            link.stop()


class DemoBackend(Backend):
    """Built-in fake boards, so the dashboard works with no hardware.

    With --mqtt the fake boards also publish every line to the SIMULATION
    topics (cs4447/glosa-simulation/<dev>/telemetry), exactly as a real board
    publishes to cs4447/glosa/... The server records them back from the
    broker into history-sim.db, so the whole chain -- board, broker, server,
    History tab -- can be tested with no hardware. They never use the real
    topics. Without --mqtt the demo stays fully offline.
    """

    def __init__(self, hub: Hub, recorder: Recorder | None,
                 bridge: Any = None) -> None:
        super().__init__(hub)
        from fake_device import DemoPair
        self.pair = DemoPair()
        self.recorder = recorder
        self.bridge = bridge
        hub.set_serial("junction", True)
        hub.set_serial("car", True)

    def _emit(self, channel: str, msg: dict[str, Any]) -> None:
        self.hub.note_device_message(channel, msg)
        if self.recorder:
            self.recorder.write(channel, msg)
        if self.bridge:
            from mqtt_bridge import topic_for
            self.bridge.publish(topic_for("sim", channel), msg)

    def send(self, dev: str, line: str) -> bool:
        msg = extract_json(line)
        if msg is None:
            return False
        for channel, out in self.pair.command(dev, msg):
            self._emit(channel, out)
        return True

    async def run(self) -> None:
        last = time.monotonic()
        while True:
            await asyncio.sleep(0.02)
            now = time.monotonic()
            dt = (now - last) * 1000.0
            last = now
            if self.bridge:
                # Publishing makes the fakes "online": their heartbeats say
                # so, the way a real board's would.
                self.pair.set_network(True, True, self.bridge.connected)
            for channel, msg in self.pair.tick(dt):
                self._emit(channel, msg)


class ReplayBackend(Backend):
    """Play a recorded session back at its original pace, looping."""

    def __init__(self, hub: Hub, path: pathlib.Path, loop_forever: bool) -> None:
        super().__init__(hub)
        self.rows: list[dict[str, Any]] = []
        with path.open("r", encoding="utf-8") as fh:
            for line in fh:
                line = line.strip()
                if not line:
                    continue
                with contextlib.suppress(json.JSONDecodeError):
                    self.rows.append(json.loads(line))
        self.loop_forever = loop_forever
        hub.set_serial("junction", True)
        hub.set_serial("car", True)
        print(f"  replaying {len(self.rows)} messages from {path}", flush=True)

    def send(self, dev: str, line: str) -> bool:
        # A recording cannot respond. Say so rather than silently ignore it,
        # so nobody spends the demo wondering why a button does nothing.
        msg = extract_json(line) or {}
        self.hub.note_device_message(dev, {
            "t": "ack", "dev": dev, "id": msg.get("id", 0), "ok": False,
            "err": "replay", "ms": 0, "seq": 0,
        })
        return True

    async def run(self) -> None:
        if not self.rows:
            return
        while True:
            t0 = time.monotonic()
            for row in self.rows:
                target = t0 + row.get("at_ms", 0) / 1000.0
                delay = target - time.monotonic()
                if delay > 0:
                    await asyncio.sleep(delay)
                self.hub.note_device_message(row.get("dev", "junction"),
                                             row.get("msg", {}))
            if not self.loop_forever:
                return
            await asyncio.sleep(1.0)


# --------------------------------------------------------------- the app ----

def build_app(hub: Hub, backend: Backend,
              stores: dict[str, HistoryStore] | None = None,
              bridge: Any = None) -> FastAPI:
    next_id = {"n": 1}

    async def conn_ticker() -> None:
        """Refresh the heartbeat ages once a second so a badge can go red."""
        while True:
            await asyncio.sleep(1.0)
            hub.tick_conn()

    @asynccontextmanager
    async def lifespan(_app: FastAPI):
        # The hub needs the running loop before any serial thread publishes,
        # because that is how a thread hands work to asyncio.
        hub.bind_loop(asyncio.get_running_loop())
        tasks = [
            asyncio.create_task(hub.pump()),
            asyncio.create_task(backend.run()),
            asyncio.create_task(conn_ticker()),
        ]
        try:
            yield
        finally:
            for task in tasks:
                task.cancel()
            await asyncio.gather(*tasks, return_exceptions=True)

    app = FastAPI(title="traffic-glosa dashboard", lifespan=lifespan)

    # Each server start stamps the page's .css and .js links with a new
    # ?v=, so a browser holding files from an older version (cached before
    # these files were sent no-cache) cannot reuse them: to it they are new
    # addresses. Without this a pulled update can show half-old, e.g. a tab
    # whose styles are missing.
    version = str(int(time.time()))

    @app.get("/")
    async def index() -> HTMLResponse:
        page = (STATIC_DIR / "index.html").read_text(encoding="utf-8")
        page = re.sub(r'(/static/[\w.-]+\.(?:css|js))"', rf'\1?v={version}"', page)
        return HTMLResponse(page, headers={"Cache-Control": "no-cache"})

    @app.get("/api/history")
    async def history(source: str = "real", minutes: float = 60) -> dict[str, Any]:
        """The four History graphs for one source (real or sim), covering the
        last `minutes`. Worked out on a worker thread: a long window is a few
        thousand rows, and the event loop must keep serving the live view."""
        if source not in SOURCES:
            source = "real"
        since = time.time() - max(1.0, minutes) * 60
        store = (stores or {}).get(source)
        series = await asyncio.to_thread(store.series, since) if store else {}
        return {
            "source": source,
            "since": since,
            "now": time.time(),
            "mqtt": bridge.status() if bridge else {"enabled": False},
            "series": series,
        }

    @app.websocket("/ws")
    async def ws_endpoint(ws: WebSocket) -> None:
        await ws.accept()
        await hub.add(ws)
        try:
            while True:
                raw = await ws.receive_text()
                try:
                    req = json.loads(raw)
                except json.JSONDecodeError:
                    continue

                dev = req.get("dev")
                cmd = req.get("cmd")
                args = req.get("args") or {}
                if dev not in ("junction", "car") or not isinstance(cmd, str):
                    continue

                err = validate_command(dev, cmd, args)
                if err:
                    await ws.send_text(json.dumps(
                        {"ch": "rejected", "dev": dev, "cmd": cmd, "err": err}))
                    continue

                cmd_id = next_id["n"]
                next_id["n"] += 1
                line = build_command(cmd, cmd_id, args)

                ok = backend.send(dev, line)
                # Tell the browser which id this control owns, so it can match
                # the ack that comes back from the device.
                await ws.send_text(json.dumps({
                    "ch": "sent", "dev": dev, "cmd": cmd, "id": cmd_id,
                    "ok": ok, "line": line,
                }))
                hub.publish({"ch": "log", "dev": dev, "text": f"> {line}"})
        except WebSocketDisconnect:
            pass
        finally:
            hub.remove(ws)

    app.mount("/static", NoCacheStatic(directory=str(STATIC_DIR)), name="static")
    return app


class NoCacheStatic(StaticFiles):
    """Static files the browser must re-check every load. Without this it
    may keep an old style.css or app.js for a while after a git pull, and a
    half-old dashboard breaks in confusing ways. Re-checking costs one tiny
    request per file on localhost; unchanged files still come back as 304."""

    def file_response(self, *args: Any, **kwargs: Any) -> Any:
        resp = super().file_response(*args, **kwargs)
        resp.headers["Cache-Control"] = "no-cache"
        return resp


# ------------------------------------------------------------------- CLI ----

def autodetect() -> dict[str, str]:
    """Guess the two ports. The boards are identical CH340 bridges, so there
    is nothing to tell them apart -- we take the two lowest-numbered and say
    loudly which guess we made, because getting it backwards is easy and
    confusing."""
    if list_ports is None:
        return {}
    cands = sorted(p.device for p in list_ports.comports()
                   if "CH340" in (p.description or "") or "USB" in (p.description or ""))
    if len(cands) < 2:
        return {}
    guess = {"car": cands[0], "junction": cands[1]}
    print(f"  auto-detected: car={guess['car']}  junction={guess['junction']}")
    print("  (if that is backwards, pass --junction and --car explicitly)")
    return guess


def main() -> int:
    ap = argparse.ArgumentParser(
        description="traffic-glosa web dashboard",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__)
    ap.add_argument("--junction", metavar="PORT", help="e.g. COM5")
    ap.add_argument("--car", metavar="PORT", help="e.g. COM4")
    ap.add_argument("--demo", action="store_true",
                    help="built-in fake boards, no hardware needed")
    ap.add_argument("--record", metavar="FILE",
                    help="append every message to FILE as JSONL")
    ap.add_argument("--replay", metavar="FILE",
                    help="play a recorded session back instead of using serial")
    ap.add_argument("--once", action="store_true",
                    help="with --replay, stop at the end instead of looping")
    ap.add_argument("--mqtt", action="store_true",
                    help="connect to the course broker and record history")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8000)
    args = ap.parse_args()

    if not STATIC_DIR.is_dir():
        print(f"missing {STATIC_DIR}", file=sys.stderr)
        return 1

    hub = Hub()
    recorder = Recorder(pathlib.Path(args.record)) if args.record else None

    # flush everywhere below: stdout is block-buffered when redirected, and
    # the URL is the one thing the user must see before uvicorn takes over.
    print("traffic-glosa dashboard", flush=True)

    # History files are always opened (reading them is offline); only --mqtt
    # connects to the broker to add to them. Set up before the backend,
    # because the demo backend publishes through the same connection.
    stores = open_stores()
    bridge = None
    if args.mqtt:
        from mqtt_bridge import MqttBridge
        try:
            bridge = MqttBridge(stores, log=lambda text: print(f"  {text}", flush=True))
        except RuntimeError as exc:
            print(exc, file=sys.stderr)
            return 1
        bridge.start()

    if args.replay:
        backend: Backend = ReplayBackend(hub, pathlib.Path(args.replay),
                                         not args.once)
    elif args.demo:
        if bridge:
            print("  --demo --mqtt: fake boards publish to cs4447/glosa-simulation/...",
                  flush=True)
        else:
            print("  --demo: built-in fake junction and car (offline)", flush=True)
        backend = DemoBackend(hub, recorder, bridge)
    else:
        ports = {}
        if args.junction:
            ports["junction"] = args.junction
        if args.car:
            ports["car"] = args.car
        if not ports:
            ports = autodetect()
        if not ports:
            print("\nNo ports given and could not auto-detect.\n"
                  "Pass them explicitly, or use --demo:\n"
                  "    python host/server.py --junction COM5 --car COM4\n"
                  "    python host/server.py --demo", file=sys.stderr)
            if list_ports is not None:
                print("\nPorts seen:", file=sys.stderr)
                for p in list_ports.comports():
                    print(f"  {p.device:<12} {p.description}", file=sys.stderr)
            return 1
        if serial is None:
            print("pyserial is not installed; use --demo or install it",
                  file=sys.stderr)
            return 1
        for dev, port in ports.items():
            print(f"  {dev}: {port}", flush=True)
        backend = SerialBackend(hub, ports, recorder)

    app = build_app(hub, backend, stores, bridge)

    url = f"http://{'localhost' if args.host in ('127.0.0.1', '0.0.0.0') else args.host}:{args.port}/"
    print(f"""
  ==> open this in a browser:
  ==> {url}

  P  presentation mode (junction view full-screen)
  F  browser full-screen
  Ctrl+C to stop
""", flush=True)

    try:
        uvicorn.run(app, host=args.host, port=args.port, log_level="warning")
    except KeyboardInterrupt:
        pass
    finally:
        backend.stop()
        if bridge:
            bridge.stop()
        for store in stores.values():
            store.close()
        if recorder:
            recorder.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
