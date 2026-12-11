"""
test_history.py -- checks for host/history.py, using the fake boards from
fake_device.py so no hardware or network is needed.

    python host/test_history.py
"""

from __future__ import annotations

import pathlib
import statistics
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).parent))

from fake_device import DemoPair  # noqa: E402
from history import HistoryStore, links, misses  # noqa: E402

T0 = 1_000_000.0       # an arbitrary wall-clock start for the fake run


def run_demo(store: HistoryStore, seconds: float, step_ms: float = 20.0,
             start: float = T0) -> None:
    """Feed `seconds` of the fake junction and car into the store, each
    message arriving the moment it is sent."""
    pair = DemoPair()
    t = 0.0
    while t < seconds * 1000:
        t += step_ms
        for dev, msg in pair.tick(step_ms):
            store.add(dev, msg, start + t / 1000)


class HistoryTest(unittest.TestCase):

    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory()
        self.store = HistoryStore(pathlib.Path(self._dir.name) / "h.db")

    def tearDown(self) -> None:
        self.store.close()
        self._dir.cleanup()

    def test_demo_run_gives_all_four_series(self) -> None:
        run_demo(self.store, 300)
        s = self.store.series(0)

        # One South green every 40 s cycle, minus the first ones before the
        # car has a countdown to compare. The fake car is fed the junction's
        # broadcast, so once it has one its error should be tiny.
        errors = [p["error_ms"] for p in s["prediction_error"]]
        self.assertGreaterEqual(len(errors), 4)
        self.assertLess(abs(statistics.median(errors)), 500)

        self.assertTrue(s["learning"])
        self.assertGreater(s["learning"][-1]["cycles"], 2)

        # The fake boards never miss a deadline.
        self.assertTrue(s["misses"]["junction"])
        self.assertEqual(sum(m["misses"] for m in s["misses"]["junction"]), 0)

        # Offline fake boards report wifi_set false, like a real board with no
        # SSID: one unbroken "not set up" span.
        self.assertEqual([x["state"] for x in s["links"]["junction"]], ["not_set_up"])

    def test_publishing_demo_reports_online(self) -> None:
        # What server.py --demo --mqtt does while the broker is connected.
        pair = DemoPair()
        pair.set_network(True, True, True)
        t = 0.0
        while t < 5000:
            t += 20
            for dev, msg in pair.tick(20):
                self.store.add(dev, msg, T0 + t / 1000)
        states = {dev: [x["state"] for x in spans]
                  for dev, spans in self.store.series(0)["links"].items()}
        self.assertEqual(states, {"junction": ["online"], "car": ["online"]})

    def test_learned_mode_error_matches_the_cycle_the_car_learned(self) -> None:
        # Broadcast off: the car must predict from what it learned. The fake
        # junction's cycle alternates 40 s and 48 s (a crossing every 2 min),
        # so a car that learned ~43 s is a few seconds off either way -- and
        # the error series must say exactly that, with the right sign.
        pair = DemoPair()
        pair.junction.command({"cmd": "broadcast", "id": 1, "broadcast": "off"})
        t = 0.0
        while t < 400_000:
            t += 20
            for dev, msg in pair.tick(20):
                self.store.add(dev, msg, T0 + t / 1000)

        points = self.store.series(0)["prediction_error"]
        self.assertGreaterEqual(len(points), 4)
        self.assertTrue(all(p["src"] == "learned" for p in points))
        self.assertTrue(all(abs(p["error_ms"]) < 10_000 for p in points))
        # Some early, some late: the learned cycle sits between 40 s and 48 s.
        self.assertTrue(any(p["error_ms"] > 0 for p in points))
        self.assertTrue(any(p["error_ms"] < 0 for p in points))

    def test_buffered_lines_go_back_where_they_belong(self) -> None:
        # A board sends at ms 0..30 s; the lines from 10-20 s are held back by
        # an outage and all arrive at once at 25 s.
        for ms in range(0, 30_000, 1000):
            arrives = T0 + 25 if 10_000 <= ms < 20_000 else T0 + ms / 1000
            self.store.add("junction", {"t": "hb", "ms": ms}, arrives)
        ts = [row[0] for row in self.store._rows("junction", "hb", 0)]
        expected = [T0 + ms / 1000 for ms in range(0, 30_000, 1000)]
        for got, want in zip(ts, expected):
            self.assertAlmostEqual(got, want, places=3)

    def test_reboot_starts_a_new_clock(self) -> None:
        self.store.add("car", {"t": "hb", "ms": 60_000}, T0 + 60)
        self.store.add("car", {"t": "hb", "ms": 1_000}, T0 + 70)   # rebooted
        rows = self.store._rows("car", "hb", 0)
        self.assertEqual([r[1] for r in rows], [0, 1])             # boot numbers
        self.assertAlmostEqual(rows[1][0], T0 + 70, places=3)

    def test_restarting_the_server_keeps_runs_in_time_order(self) -> None:
        # Two server sessions on one file. The second run's board clock
        # starts from 0 again (a fresh fake board, or a real board that
        # rebooted while the laptop was off). Its rows must not be
        # interleaved with the first run's.
        path = self.store.path
        run_demo(self.store, 60)
        self.store.close()
        self.store = HistoryStore(path)
        run_demo(self.store, 60, start=T0 + 600)
        ts = [p["ts"] for p in self.store.series(0)["learning"]]
        self.assertEqual(ts, sorted(ts))
        self.assertTrue(any(t > T0 + 600 for t in ts))

    def test_misses_counts_increases_and_survives_a_reset(self) -> None:
        stats = [(T0 + i, 0, i * 1000, {"misses": m, "period_us": {"max": 10_000}})
                 for i, m in enumerate([0, 0, 2, 3, 0, 1])]  # reset after 3
        total = sum(row["misses"] for row in misses(stats))
        self.assertEqual(total, 3 + 1)

    def test_links_shows_gaps_and_states(self) -> None:
        def hb(ts, **kw):
            return (T0 + ts, 0, int(ts * 1000), {"t": "hb", **kw})
        rows = [hb(0, wifi=True, mqtt=True), hb(1, wifi=True, mqtt=True),
                hb(2, wifi=True, mqtt=False),
                hb(10, wifi=False, mqtt=False),              # 8 s of silence
                hb(11, wifi_set=False, wifi=False, mqtt=False)]
        states = [s["state"] for s in links(rows)]
        self.assertEqual(states, ["online", "wifi", "no_data", "offline", "not_set_up"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
