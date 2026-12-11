"""
mqtt_bridge.py -- the laptop's link to the course MQTT broker.

Only used with `server.py --mqtt`. Without that flag the server never touches
the network, because the interview room may be offline.

It subscribes to the telemetry of both the real boards and the simulated ones
and writes each message into the matching history file:

    cs4447/glosa/<dev>/telemetry             -> history-real.db
    cs4447/glosa-simulation/<dev>/telemetry  -> history-sim.db

paho-mqtt runs the connection on its own background thread and reconnects by
itself (1 s, doubling to 30 s), so a broker that is down or a laptop with no
internet costs history, never the dashboard.
"""

from __future__ import annotations

import json
import threading
import time
import uuid
from typing import Any, Callable

try:
    import paho.mqtt.client as mqtt
except ImportError:
    mqtt = None

from history import HistoryStore

BROKER_HOST = "alderaan.software-engineering.ie"
BROKER_PORT = 1883
TEAM = "glosa"

# Topic namespace -> history source. Kept as one table so "which topic is
# real" is decided in exactly one place.
NAMESPACES = {
    f"cs4447/{TEAM}": "real",
    f"cs4447/{TEAM}-simulation": "sim",
}


def topic_for(source: str, dev: str, kind: str = "telemetry") -> str:
    """The topic a board of this source uses, e.g. topic_for("sim", "car")."""
    for ns, src in NAMESPACES.items():
        if src == source:
            return f"{ns}/{dev}/{kind}"
    raise ValueError(source)


class MqttBridge:
    """Subscribes to both namespaces and files every message by source."""

    def __init__(self, stores: dict[str, HistoryStore],
                 log: Callable[[str], None] = print,
                 host: str = BROKER_HOST, port: int = BROKER_PORT) -> None:
        if mqtt is None:
            raise RuntimeError(
                "paho-mqtt is not installed. Run:\n"
                "    python -m pip install -r host/requirements.txt")
        self.stores = stores
        self.log = log
        self.host = host
        self.port = port
        self.connected = False
        self.last_rx: dict[str, float] = {}      # source -> time of last message
        self._lock = threading.Lock()

        # A unique id: two of us running the dashboard at once must not kick
        # each other off the broker.
        self._client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2,
                                   client_id=f"glosa-host-{uuid.uuid4().hex[:8]}")
        self._client.reconnect_delay_set(min_delay=1, max_delay=30)
        self._client.on_connect = self._on_connect
        self._client.on_disconnect = self._on_disconnect
        self._client.on_message = self._on_message

    def start(self) -> None:
        # connect_async + loop_start: returns at once, connects on paho's own
        # thread, and keeps retrying if the broker is unreachable.
        self._client.connect_async(self.host, self.port, keepalive=30)
        self._client.loop_start()
        self.log(f"mqtt: connecting to {self.host}:{self.port}")

    def stop(self) -> None:
        self._client.loop_stop()
        self._client.disconnect()

    def publish(self, topic: str, payload: dict[str, Any]) -> None:
        """QoS 0, like the boards. Dropped silently while disconnected."""
        if self.connected:
            self._client.publish(topic, json.dumps(payload, separators=(",", ":")))

    def status(self) -> dict[str, Any]:
        with self._lock:
            return {"enabled": True, "connected": self.connected,
                    "broker": f"{self.host}:{self.port}",
                    "last_rx": dict(self.last_rx)}

    # -- paho callbacks (paho's thread) --------------------------------------

    def _on_connect(self, client, _userdata, _flags, reason, _props) -> None:
        if reason.is_failure:
            self.log(f"mqtt: broker refused the connection ({reason})")
            return
        self.connected = True
        # Subscribe on every connect: the broker forgets us when we drop.
        for ns in NAMESPACES:
            client.subscribe(f"{ns}/+/telemetry", qos=0)
        self.log(f"mqtt: connected, recording {', '.join(NAMESPACES)}")

    def _on_disconnect(self, _client, _userdata, _flags, reason, _props) -> None:
        if self.connected:
            self.log(f"mqtt: disconnected ({reason}), retrying")
        self.connected = False

    def _on_message(self, _client, _userdata, message) -> None:
        parts = message.topic.split("/")   # cs4447 / <team> / <dev> / telemetry
        if len(parts) != 4:
            return
        source = NAMESPACES.get(f"{parts[0]}/{parts[1]}")
        dev = parts[2]
        if source is None or dev not in ("junction", "car"):
            return
        try:
            msg = json.loads(message.payload)
        except (ValueError, UnicodeDecodeError):
            return
        if not isinstance(msg, dict):
            return
        now = time.time()
        self.stores[source].add(dev, msg, now)
        with self._lock:
            self.last_rx[source] = now
