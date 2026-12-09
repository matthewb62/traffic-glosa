#!/usr/bin/env python3
"""
console.py -- a serial console for the traffic-glosa boards.

Why this exists: `idf.py monitor` is built for reading logs, not for typing
JSON commands, and on Windows it does not take pasted input reliably. This
does the one job we need on the bench -- show what the board is saying in a
readable form, and send commands without typing JSON by hand.

pyserial is the only dependency.

    python host/console.py COM5          # junction
    python host/console.py COM4          # car
    python host/console.py COM5 -v       # show heartbeats and stats too

Press ? then Enter for the key list, q to quit.

This is a bench tool, deliberately separate from the web dashboard in
docs/DESIGN.md section 11. It speaks exactly the same protocol, so anything
that works here will work there.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
import threading
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit(
        "pyserial is not installed. Run:\n"
        "    python -m pip install pyserial"
    )

BAUD = 115200

# How often an unchanged `pred` line is reprinted. The car sends five a
# second, which is right for a dashboard redraw and far too fast to read.
PRED_THROTTLE_S = 1.0

# The host treats this much silence as a lost board (docs/DESIGN.md s.7).
HB_TIMEOUT_S = 3.0


# --------------------------------------------------------------- colour ----

class C:
    """ANSI colours, blanked out if the terminal cannot take them."""
    RESET = "\033[0m"
    DIM = "\033[2m"
    BOLD = "\033[1m"
    RED = "\033[31m"
    GREEN = "\033[32m"
    YELLOW = "\033[33m"
    BLUE = "\033[34m"
    CYAN = "\033[36m"
    GREY = "\033[90m"

    @classmethod
    def disable(cls) -> None:
        for name in dir(cls):
            if name.isupper():
                setattr(cls, name, "")


def enable_ansi() -> None:
    """Turn on VT escape processing in the Windows console.

    Windows 10 and 11 can do ANSI colour but do not enable it for a plain
    python.exe by default. This is the stdlib way to ask; if it fails we fall
    back to no colour rather than printing escape codes at the user.
    """
    if os.name != "nt":
        return
    try:
        import ctypes

        kernel32 = ctypes.windll.kernel32
        # -11 = STD_OUTPUT_HANDLE, 0x4 = ENABLE_VIRTUAL_TERMINAL_PROCESSING
        handle = kernel32.GetStdHandle(-11)
        mode = ctypes.c_uint32()
        if not kernel32.GetConsoleMode(handle, ctypes.byref(mode)):
            raise OSError
        kernel32.SetConsoleMode(handle, mode.value | 0x4)
    except Exception:
        C.disable()


# ------------------------------------------------------------- formatting --

# Which C attribute colours each lamp name. Stored as the ATTRIBUTE NAME, not
# the escape string, so that --no-color still works: a dict of escape strings
# built at import time would keep the colours it captured before C.disable().
LIGHT_COLOUR_ATTR = {"RED": "RED", "AMBER": "YELLOW", "GREEN": "GREEN"}


def fmt_ms(ms: int | None) -> str:
    """Milliseconds as seconds, or a dash when the value is unknown."""
    if ms is None:
        return "   --  "
    return f"{ms / 1000:6.1f}s"


def stamp(msg: dict) -> str:
    return f"{C.GREY}[{msg.get('ms', 0) / 1000:9.1f}s]{C.RESET}"


def light(name: str) -> str:
    colour = getattr(C, LIGHT_COLOUR_ATTR.get(name, "_none"), "")
    return f"{colour}{name:<5}{C.RESET}"


def fmt_state(m: dict) -> str:
    bits = [
        f"{C.BOLD}{m.get('approach', '?'):<2}{C.RESET}",
        light(str(m.get("light", "?"))),
        f"rem {fmt_ms(m.get('remaining_ms'))}",
        f"ped {light(str(m.get('ped', '?')))}",
        f"{m.get('n_active', '?')} appr",
        f"{m.get('mode', '?'):<6}",
        "RUN " if m.get("running") else f"{C.DIM}stop{C.RESET}",
    ]
    if m.get("ped_waiting"):
        bits.append(f"{C.CYAN}PED WAITING{C.RESET}")
    if m.get("load"):
        bits.append(f"{C.YELLOW}LOAD{C.RESET}")
    if not m.get("broadcast", True):
        bits.append(f"{C.DIM}bcast off{C.RESET}")
    greens = m.get("green_ms")
    if isinstance(greens, list):
        bits.append(f"{C.DIM}green {'/'.join(str(g // 1000) for g in greens)}s{C.RESET}")
    return "  ".join(bits)


def fmt_pred(m: dict) -> str:
    conf = m.get("conf", 0)
    # The confidence bar is the fastest way to see the model settling.
    filled = int(round(float(conf) * 10))
    bar = "#" * filled + "." * (10 - filled)

    src = str(m.get("src", "?"))
    src_s = f"{C.CYAN}{src:<9}{C.RESET}" if src == "broadcast" else f"{src:<9}"

    cycle = m.get("cycle_ms") or 0
    raw = m.get("raw") or [0, 0]

    return "  ".join([
        f"{C.BOLD}{m.get('watching', '?'):<2}{C.RESET}",
        light(str(m.get("light", "?"))),
        f"eta {fmt_ms(m.get('eta_green_ms'))}",
        f"conf {bar} {float(conf) * 100:3.0f}%",
        src_s,
        f"cyc {m.get('cycles', 0):>3}",
        f"len {cycle / 1000:5.1f}s",
        f"{C.DIM}raw {raw[0]:>4}/{raw[1]:<4}{C.RESET}",
    ])


def fmt_stats(m: dict) -> str:
    p = m.get("period_us", {})
    e = m.get("exec_us", {})
    misses = m.get("misses", 0)
    miss_s = (f"{C.RED}misses {misses}{C.RESET}" if misses
              else f"{C.GREEN}misses 0{C.RESET}")
    return "  ".join([
        f"period min {p.get('min', 0):>6} avg {p.get('avg', 0):>6} max {p.get('max', 0):>6} us",
        f"exec max {e.get('max', 0):>5} us",
        miss_s,
        f"drops {m.get('drops', 0)}",
        f"{C.YELLOW}LOAD{C.RESET}" if m.get("load") else "",
        f"{C.DIM}hist {m.get('hist', [])}{C.RESET}",
    ])


def fmt_rt(m: dict) -> str:
    rows = [f"{C.BOLD}{'task':<16}{'prio':>5}{'core':>6}{'cpu%':>8}{'stack free':>12}{C.RESET}"]
    for t in m.get("tasks", []):
        core = t.get("core", -1)
        rows.append(
            f"{t.get('name', '?'):<16}{t.get('prio', 0):>5}"
            f"{('-' if core < 0 else core):>6}"
            f"{t.get('cpu', 0):>8.1f}{t.get('stack_free', 0):>12}"
        )
    return "\n".join("    " + r for r in rows)


# ------------------------------------------------------------- the reader --

class Reader:
    """Reads lines off the port and prints them, filtering the noisy ones."""

    def __init__(self, verbose: bool) -> None:
        self.verbose = verbose
        self.last_state_key: tuple | None = None
        self.last_pred_at = 0.0
        self.last_pred_key: tuple | None = None
        self.last_hb = 0.0
        self.warned_silent = False
        self.lock = threading.Lock()

    # -- filters ----------------------------------------------------------

    def state_changed(self, m: dict) -> bool:
        """`state` arrives every 500 ms even when nothing has changed, so we
        print only when a field a person would notice actually moves.
        remaining_ms is deliberately excluded -- it changes every time."""
        key = (
            m.get("approach"), m.get("light"), m.get("ped"),
            m.get("ped_waiting"), m.get("n_active"), m.get("mode"),
            m.get("running"), m.get("broadcast"), m.get("load"),
            tuple(m.get("green_ms") or ()),
        )
        if key == self.last_state_key:
            return False
        self.last_state_key = key
        return True

    def pred_worth_printing(self, m: dict) -> bool:
        """Five a second is unreadable. Print immediately on anything
        qualitative changing, otherwise once a second."""
        eta = m.get("eta_green_ms")
        key = (
            m.get("light"), m.get("src"), m.get("cycles"),
            eta is None,
            # bucket the countdown so crossing into the last 3 s shows at once
            None if eta is None else int(eta) // 3000,
        )
        now = time.monotonic()
        if key != self.last_pred_key:
            self.last_pred_key = key
            self.last_pred_at = now
            return True
        if now - self.last_pred_at >= PRED_THROTTLE_S:
            self.last_pred_at = now
            return True
        return False

    # -- printing ---------------------------------------------------------

    def emit(self, text: str) -> None:
        with self.lock:
            # \r clears the input line we may have drawn, so device output
            # does not land in the middle of what the user is typing.
            sys.stdout.write("\r\033[K" + text + "\n")
            sys.stdout.flush()

    def handle_line(self, line: str) -> None:
        line = line.strip()
        if not line:
            return

        # Protocol lines start with '{'. Anything else is the board's log
        # output -- the rule that lets both share UART0.
        brace = line.find("{")
        if brace < 0:
            self.emit(f"{C.GREY}  |  {line}{C.RESET}")
            return

        try:
            m = json.loads(line[brace:])
        except json.JSONDecodeError:
            self.emit(f"{C.GREY}  |  {line}{C.RESET}")
            return

        t = m.get("t")

        if t == "hb":
            self.last_hb = time.monotonic()
            self.warned_silent = False
            if self.verbose:
                self.emit(f"{stamp(m)} {C.DIM}HB    wifi={m.get('wifi')} "
                          f"mqtt={m.get('mqtt')} heap={m.get('heap')}{C.RESET}")
            return

        if t == "state":
            if self.verbose or self.state_changed(m):
                self.emit(f"{stamp(m)} {C.BLUE}STATE{C.RESET} {fmt_state(m)}")
            return

        if t == "pred":
            if self.verbose or self.pred_worth_printing(m):
                self.emit(f"{stamp(m)} {C.BLUE}PRED {C.RESET} {fmt_pred(m)}")
            return

        if t == "ack":
            if m.get("ok"):
                self.emit(f"{stamp(m)} {C.GREEN}ACK  {C.RESET} "
                          f"#{m.get('id')} ok")
            else:
                self.emit(f"{stamp(m)} {C.RED}ACK  {C.RESET} "
                          f"#{m.get('id')} {C.RED}FAILED{C.RESET} "
                          f"err={m.get('err')}")
            return

        if t == "stats":
            if self.verbose:
                self.emit(f"{stamp(m)} {C.CYAN}STATS{C.RESET} {fmt_stats(m)}")
            else:
                # Always show a miss: it is the one number that matters.
                if m.get("misses"):
                    self.emit(f"{stamp(m)} {C.RED}STATS{C.RESET} {fmt_stats(m)}")
            return

        if t == "rt":
            self.emit(f"{stamp(m)} {C.CYAN}RT{C.RESET}\n{fmt_rt(m)}")
            return

        self.emit(f"{stamp(m)} {C.DIM}{t}  {line[brace:]}{C.RESET}")

    def check_silence(self) -> None:
        if self.last_hb == 0.0:
            return
        if (not self.warned_silent
                and time.monotonic() - self.last_hb > HB_TIMEOUT_S):
            self.warned_silent = True
            self.emit(f"{C.RED}!! no heartbeat for {HB_TIMEOUT_S:.0f}s "
                      f"-- board silent{C.RESET}")


# ------------------------------------------------------------- commands ----

# Single keys, as asked for. Each value is (cmd, extra fields).
SHORTCUTS: dict[str, tuple[str, dict]] = {
    "l": ("lamp_test", {}),
    "s": ("start", {}),
    "x": ("stop", {}),
    "r": ("mode", {"mode": "rush"}),
    "n": ("mode", {"mode": "normal"}),
    "2": ("set_approaches", {"n": 2}),
    "3": ("set_approaches", {"n": 3}),
    "4": ("set_approaches", {"n": 4}),
    "o": ("load", {"load": "on"}),
    "f": ("load", {"load": "off"}),
    "z": ("reset_model", {}),
    "t": ("stats", {}),
    "p": ("pin_dump", {}),
}

# The one-approach lamp_test runs these steps, each for CFG_LAMP_SOLO_MS in
# junction/main/config.h. Kept in step with run_lamp_test_one() in lights.c.
LAMP_SOLO_S = 5.0
LAMP_SOLO_STEPS = ("all dark", "RED only", "AMBER only", "GREEN only", "all dark")


def help_text() -> str:
    return f"""
    {C.BOLD}keys{C.RESET} (press the key, then Enter)
      {C.BOLD}l{C.RESET}  lamp_test -- all 14 lamps in turn, 300 ms each
      {C.BOLD}s{C.RESET}  start                  {C.BOLD}x{C.RESET}  stop
      {C.BOLD}r{C.RESET}  mode rush              {C.BOLD}n{C.RESET}  mode normal
      {C.BOLD}2{C.RESET}  approaches N,E         {C.BOLD}3{C.RESET}  approaches N,E,S
      {C.BOLD}4{C.RESET}  approaches all         {C.BOLD}z{C.RESET}  reset_model (car)
      {C.BOLD}o{C.RESET}  load on                {C.BOLD}f{C.RESET}  load off
      {C.BOLD}t{C.RESET}  stats now              {C.BOLD}p{C.RESET}  pin_dump (junction)
      {C.BOLD}e{C.RESET}  lamp_test East only, slow, one pin at a time

    {C.BOLD}words{C.RESET}
      rt                     per-task CPU and stack
      g <N|E|S|W> <ms>       set_timing, e.g.  g S 8000
      b on | b off           broadcast on/off
      lt <N|E|S|W>           lamp_test one approach, e.g.  lt S
      v                      toggle verbose (show hb/stats, every pred)
      ?                      this list
      q                      quit
      {{...}}                  any raw JSON line, sent as typed
"""



class Sender:
    def __init__(self, port: serial.Serial, reader: Reader) -> None:
        self.port = port
        self.reader = reader
        self.next_id = 1

    def send_raw(self, line: str) -> None:
        self.port.write((line + "\n").encode("utf-8"))
        self.port.flush()
        self.reader.emit(f"{C.GREY}  >  {line}{C.RESET}")

    def send_cmd(self, cmd: str, extra: dict | None = None) -> None:
        msg = {"t": "cmd", "id": self.next_id, "cmd": cmd}
        if extra:
            msg.update(extra)
        self.next_id += 1
        self.send_raw(json.dumps(msg, separators=(",", ":")))

    def lamp_test_one(self, approach: str) -> None:
        """Send a one-approach lamp_test and narrate its steps as they run.

        The board does not report each step (the control task never prints),
        so this prints the schedule on its own clock. It starts the moment the
        command is sent, which is close enough at 5 s per step.
        """
        self.send_cmd("lamp_test", {"approach": approach})

        def narrate() -> None:
            for i, step in enumerate(LAMP_SOLO_STEPS, 1):
                self.reader.emit(f"{C.BOLD}{C.CYAN}  [{approach} lamp test "
                                 f"{i}/{len(LAMP_SOLO_STEPS)}]  {step}{C.RESET}")
                time.sleep(LAMP_SOLO_S)
            self.reader.emit(f"{C.CYAN}  [{approach} lamp test done -- junction "
                             f"is stopped, press s to start]{C.RESET}")

        threading.Thread(target=narrate, daemon=True).start()

    def handle_input(self, text: str) -> bool:
        """Returns False to quit."""
        text = text.strip()
        if not text:
            return True

        if text == "q":
            return False
        if text == "?":
            self.reader.emit(help_text())
            return True
        if text == "v":
            self.reader.verbose = not self.reader.verbose
            self.reader.emit(f"{C.CYAN}verbose "
                             f"{'on' if self.reader.verbose else 'off'}{C.RESET}")
            return True

        # Raw JSON, passed through untouched.
        if text.startswith("{"):
            self.send_raw(text)
            return True

        if text == "e":
            self.lamp_test_one("E")
            return True

        # Single-key shortcuts.
        if len(text) == 1 and text in SHORTCUTS:
            cmd, extra = SHORTCUTS[text]
            self.send_cmd(cmd, extra)
            return True

        parts = text.split()
        head = parts[0].lower()

        if head == "rt":
            self.send_cmd("rt")
            return True

        if head == "g" and len(parts) == 3:
            approach = parts[1].upper()
            if approach not in ("N", "E", "S", "W"):
                self.reader.emit(f"{C.RED}approach must be N, E, S or W{C.RESET}")
                return True
            try:
                green_ms = int(parts[2])
            except ValueError:
                self.reader.emit(f"{C.RED}green_ms must be a number of ms{C.RESET}")
                return True
            self.send_cmd("set_timing", {"approach": approach, "green_ms": green_ms})
            return True

        if head == "lt" and len(parts) == 2:
            approach = parts[1].upper()
            if approach not in ("N", "E", "S", "W"):
                self.reader.emit(f"{C.RED}approach must be N, E, S or W{C.RESET}")
                return True
            self.lamp_test_one(approach)
            return True

        if head == "b" and len(parts) == 2 and parts[1] in ("on", "off"):
            self.send_cmd("broadcast", {"broadcast": parts[1]})
            return True

        # Anything else: assume it is a bare command name and let the board
        # decide. An unknown one comes back as ack ok:false err:"unknown",
        # which is more useful than this script guessing.
        if len(parts) == 1:
            self.send_cmd(head)
            return True

        self.reader.emit(f"{C.RED}don't understand {text!r} -- press ? for help{C.RESET}")
        return True


# ----------------------------------------------------------------- main ----

def reader_thread(port: serial.Serial, reader: Reader, stop: threading.Event) -> None:
    buf = bytearray()
    while not stop.is_set():
        try:
            chunk = port.read(port.in_waiting or 1)
        except (serial.SerialException, OSError) as exc:
            reader.emit(f"{C.RED}!! serial lost: {exc}{C.RESET}")
            stop.set()
            return

        if chunk:
            buf.extend(chunk)
            while b"\n" in buf:
                raw, _, rest = buf.partition(b"\n")
                buf = bytearray(rest)
                reader.handle_line(raw.decode("utf-8", errors="replace"))

        reader.check_silence()


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Serial console for the traffic-glosa boards.")
    ap.add_argument("port", nargs="?",
                    help="serial port, e.g. COM5 (Windows) or /dev/ttyUSB0")
    ap.add_argument("-b", "--baud", type=int, default=BAUD)
    ap.add_argument("-v", "--verbose", action="store_true",
                    help="also show heartbeats, stats and every pred line")
    ap.add_argument("--no-color", action="store_true")
    ap.add_argument("--list", action="store_true", help="list serial ports and exit")
    args = ap.parse_args()

    # A board log line can contain bytes that are not valid UTF-8; we decode
    # with errors="replace", and on a cp1252 Windows console even the
    # replacement character can fail to encode. Make stdout forgiving rather
    # than let the console die on one bad byte.
    try:
        sys.stdout.reconfigure(errors="replace")
    except (AttributeError, OSError):
        pass

    if args.no_color:
        C.disable()
    else:
        enable_ansi()

    if args.list or not args.port:
        print("Serial ports:")
        found = list(list_ports.comports())
        if not found:
            print("  (none)")
        for p in found:
            print(f"  {p.device:<12} {p.description}")
        if not args.port:
            print("\nPass one, e.g.:  python host/console.py COM5")
        return 0

    try:
        port = serial.Serial(args.port, args.baud, timeout=0.1)
    except serial.SerialException as exc:
        print(f"could not open {args.port}: {exc}", file=sys.stderr)
        print("\nAvailable ports:", file=sys.stderr)
        for p in list_ports.comports():
            print(f"  {p.device:<12} {p.description}", file=sys.stderr)
        print("\nIf the port exists, something else probably has it open --"
              " close idf.py monitor first.", file=sys.stderr)
        return 1

    reader = Reader(verbose=args.verbose)
    stop = threading.Event()
    sender = Sender(port, reader)

    print(f"{C.BOLD}traffic-glosa console{C.RESET} on {args.port} at {args.baud} "
          f"-- ? for keys, q to quit")

    thread = threading.Thread(target=reader_thread, args=(port, reader, stop),
                              daemon=True)
    thread.start()

    try:
        while not stop.is_set():
            try:
                text = input()
            except EOFError:
                break
            if not sender.handle_input(text):
                break
    except KeyboardInterrupt:
        pass
    finally:
        stop.set()
        port.close()

    print("bye")
    return 0


if __name__ == "__main__":
    sys.exit(main())
