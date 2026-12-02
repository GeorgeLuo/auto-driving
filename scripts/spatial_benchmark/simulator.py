"""Lockstep control of the native simulator: one frame at a time, paused in between.

A trial launches its own ``automa-native-sim`` on a free loopback port, loads
a map document, and alternates ``apply`` (the command takes effect at the next
frame boundary) with ``step`` (advance one frame and read the true pose).
Steering is the harness's: -1 full left, +1 full right. Chase steers left on
+1, so the sign flips where the command is sent.
"""

from __future__ import annotations

import os
import socket
import subprocess
from collections.abc import Iterator
from contextlib import contextmanager
from dataclasses import dataclass
from math import atan2
from pathlib import Path
from typing import Any

from implementations.vehicle.chase_sim.metrics_ws import MetricsUiConnection
from implementations.vehicle.chase_sim.steering import chase_steering

SIMULATOR_DIR = Path(__file__).resolve().parents[2] / "simulator" / "native"
SIM_BIN_ENV = "AUTOMA_NATIVE_SIM_BIN"
RESERVED_PORTS = frozenset({5051, 8473})


@dataclass(frozen=True)
class SimPose:
    """The true pose in world metres; ``heading`` is ``atan2(directionZ, directionX)``."""

    frame: int
    x: float
    z: float
    heading: float


def resolve_sim_binary(override: str | Path | None = None) -> Path:
    for candidate in (override, os.environ.get(SIM_BIN_ENV), SIMULATOR_DIR / "build" / "automa-native-sim"):
        if candidate and Path(candidate).is_file():
            return Path(candidate)
    raise FileNotFoundError(f"automa-native-sim not found: pass --sim-bin or set {SIM_BIN_ENV}")


class LockstepSimulator:
    def __init__(self, connection: MetricsUiConnection) -> None:
        self._connection = connection
        self._request = 0
        self.frame = 0

    def load(self, map_document: dict[str, Any]) -> SimPose:
        """Load a map paused at frame zero and return the spawn pose."""
        self._call("pause", "ack")
        self.command("load-map", **map_document)
        self.frame = 0
        return self.pose()

    def apply(self, throttle: float, steering: float) -> None:
        """Command the vehicle from the next frame boundary on."""
        motion = "forward" if throttle > 0 else "reverse" if throttle < 0 else "none"
        receipt = self.command(
            "set-chaser-input", motion=motion, throttle=min(1.0, abs(throttle)), steering=chase_steering(steering),
        )
        if receipt["effectiveFrameIndex"] != self.frame + 1:
            raise RuntimeError("the command was accepted at the wrong frame boundary")

    def step(self) -> SimPose:
        stepped = self.command("step", frames=1)
        self.frame += 1
        if stepped["frameIndex"] != self.frame:
            raise RuntimeError("the simulator advanced an unexpected number of frames")
        return self.pose()

    def pose(self) -> SimPose:
        state = self.query("native-state")
        if state["playing"] or state["frameIdentity"]["frameIndex"] != self.frame:
            raise RuntimeError("the simulator advanced outside a step")
        pose = state["pose"]
        return SimPose(self.frame, float(pose["x"]), float(pose["z"]), atan2(pose["directionZ"], pose["directionX"]))

    def command(self, name: str, **payload: Any) -> dict[str, Any]:
        return self._call("play_game_command", "ack", commandId=name, payload=payload)["result"]

    def query(self, name: str, **payload: Any) -> dict[str, Any]:
        return self._call("play_game_query", "play_game_query_result", queryId=name, payload=payload)["result"]

    def _call(self, kind: str, response_type: str, **fields: Any) -> dict[str, Any]:
        self._request += 1
        request_id = str(self._request)
        self._connection.send_json({"type": kind, "request_id": request_id, **fields})
        while True:
            message = self._connection.recv_json()
            if message.get("request_id") != request_id:
                continue
            if message.get("type") != response_type:
                raise RuntimeError(str(message.get("error") or message))
            return message["payload"]


@contextmanager
def launch(initial_map: Path, *, sim_bin: str | Path | None = None) -> Iterator[LockstepSimulator]:
    """A dedicated simulator process on a free loopback port, closed on exit."""
    port = _free_port()
    process = subprocess.Popen(
        [str(resolve_sim_binary(sim_bin)), "--port", str(port), "--config", str(Path(initial_map).resolve())],
        cwd=SIMULATOR_DIR, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env={**os.environ, "AUTOMA_VIEWER_PORT": "0", "AUTOMA_NATIVE_RENDER_WORKERS": "1"},
    )
    try:
        assert process.stdout is not None
        if f":{port}/ws/control".encode() not in process.stdout.readline():
            error = process.stderr.read().decode("utf-8", errors="replace") if process.stderr else ""
            raise RuntimeError(f"simulator launch failed: {error}")
        with MetricsUiConnection(f"ws://127.0.0.1:{port}/ws/control", timeout_s=15) as connection:
            assert connection.sock is not None
            connection.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            connection.send_json({"type": "register", "role": "agent"})
            if connection.recv_json().get("type") != "ack":
                raise RuntimeError("simulator registration failed")
            yield LockstepSimulator(connection)
    finally:
        process.terminate()
        try:
            process.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()


def _free_port() -> int:
    for _ in range(32):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = int(probe.getsockname()[1])
        if port not in RESERVED_PORTS:
            return port
    raise RuntimeError("no free loopback port")
