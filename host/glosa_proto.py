"""
glosa_proto.py -- the host side of the wire protocol, shared by the bench
console and the web dashboard.

One place that knows how to turn a serial byte stream into protocol messages,
so console.py and server.py cannot drift apart in how they frame lines or
decide what is JSON. docs/DESIGN.md section 7 is the contract.

The framing rule that makes a shared log and protocol link work:
**every protocol line starts with '{'**, and anything else is log output.
"""

from __future__ import annotations

import json
from typing import Any, Callable, Iterator

# Longest line the devices will send. `rt` is the one message allowed past
# 256 bytes because it carries an object per task (PROTO_RT_LINE_MAX).
LINE_MAX = 1024

# Command names the devices accept, from DESIGN.md section 7. Kept here so the
# dashboard can refuse to send something no board implements rather than
# waiting for an ack that says err:"unknown".
JUNCTION_COMMANDS = frozenset({
    "start", "stop", "set_timing", "set_approaches", "mode",
    "broadcast", "load", "stats", "rt", "lamp_test", "pin_dump",
})
CAR_COMMANDS = frozenset({"start", "stop", "reset_model", "stats", "rt"})


def extract_json(line: str) -> dict[str, Any] | None:
    """Parse one serial line as a protocol message, or return None.

    Scans for the first '{' rather than requiring the line to begin with one:
    a log line and a protocol line can be flushed into the same write if the
    device is very busy, and recovering the JSON tail is better than throwing
    the message away. Anything that does not parse is log output.
    """
    brace = line.find("{")
    if brace < 0:
        return None
    try:
        msg = json.loads(line[brace:])
    except (json.JSONDecodeError, ValueError):
        return None
    return msg if isinstance(msg, dict) else None


class LineAssembler:
    """Turns arbitrary byte chunks into complete text lines.

    Serial reads do not respect line boundaries, so a partial line has to
    survive between reads. An over-long line is dropped whole at the newline
    rather than parsed as a truncated prefix, which could otherwise happen to
    be valid JSON and produce a plausible but wrong message.
    """

    def __init__(self, line_max: int = LINE_MAX) -> None:
        self._buf = bytearray()
        self._line_max = line_max
        self.overflows = 0

    def feed(self, chunk: bytes) -> Iterator[str]:
        self._buf.extend(chunk)
        while b"\n" in self._buf:
            raw, _, rest = self._buf.partition(b"\n")
            self._buf = bytearray(rest)
            if len(raw) > self._line_max:
                self.overflows += 1
                continue
            text = raw.decode("utf-8", errors="replace").strip("\r\n\x00 ")
            if text:
                yield text

        # A line longer than the limit with no newline in sight: discard the
        # buffer so a device spewing binary cannot grow it without bound.
        if len(self._buf) > self._line_max * 4:
            self.overflows += 1
            self._buf.clear()


def build_command(cmd: str, cmd_id: int, args: dict[str, Any] | None = None) -> str:
    """Build one command line (no trailing newline).

    Separators are tightened because the devices cap an input line at
    PROTO_RT_LINE_MAX and there is no reason to spend bytes on whitespace.
    """
    msg: dict[str, Any] = {"t": "cmd", "id": cmd_id, "cmd": cmd}
    if args:
        msg.update(args)
    return json.dumps(msg, separators=(",", ":"))


def validate_command(dev: str, cmd: str, args: dict[str, Any]) -> str | None:
    """Return an error string if this command is wrong for this device.

    Checked host-side as well as on the device so that a mis-targeted
    dashboard control says so immediately instead of looking like it worked
    until an ack arrives. The device still validates everything itself -- this
    is a convenience, not the enforcement point.
    """
    allowed = JUNCTION_COMMANDS if dev == "junction" else CAR_COMMANDS
    if cmd not in allowed:
        return f"{dev} does not implement {cmd!r}"

    if cmd == "set_timing":
        if args.get("approach") not in ("N", "E", "S", "W"):
            return "set_timing needs approach N, E, S or W"
        green = args.get("green_ms")
        if not isinstance(green, int) or not 2000 <= green <= 30000:
            return "green_ms must be 2000-30000"
    elif cmd == "set_approaches":
        if args.get("n") not in (2, 3, 4):
            return "n must be 2, 3 or 4"
    elif cmd == "mode":
        if args.get("mode") not in ("normal", "rush"):
            return "mode must be normal or rush"
    elif cmd in ("broadcast", "load"):
        if args.get(cmd) not in ("on", "off"):
            return f"{cmd} must be on or off"
    elif cmd == "lamp_test":
        if "approach" in args and args["approach"] not in ("N", "E", "S", "W"):
            return "lamp_test approach must be N, E, S or W"
    return None


def for_each_message(chunk: bytes, assembler: LineAssembler,
                     on_message: Callable[[dict[str, Any]], None],
                     on_log: Callable[[str], None]) -> None:
    """Feed a chunk and dispatch each line as either a message or log text."""
    for line in assembler.feed(chunk):
        msg = extract_json(line)
        if msg is None:
            on_log(line)
        else:
            on_message(msg)
