"""Exercise native camera replies with the production, single-frame Chase client."""

import base64
import select
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

NATIVE = Path(__file__).resolve().parents[1]
# Import just the stdlib transport, without loading the vehicle package and its plugins.
sys.path.insert(0, str(NATIVE.parents[1] / "implementations/vehicle/chase_sim"))
from metrics_ws import MetricsUiConnection, MetricsUiWsClient


def image(observation, *, large=True):
    sensor = observation["sensor"]
    assert set(sensor) == {"image"}
    camera = sensor["image"]
    assert set(camera) == {"contentType", "rendererId", "width", "height", "dataUrl"}
    assert camera["contentType"] == "image/jpeg"
    assert (camera["width"], camera["height"]) == (640, 480)
    mime, encoded = camera["dataUrl"].split(",", 1)
    assert mime == "data:image/jpeg;base64"
    # The base64 alone must cross the 64 KiB boundary, even before the JSON envelope.
    if large:
        assert len(encoded) > 65536, "Studio must exercise a large WebSocket text frame"
    jpeg = base64.b64decode(encoded, validate=True)
    assert jpeg.startswith(b"\xff\xd8") and jpeg.endswith(b"\xff\xd9")
    # Baseline JPEG frame header: precision, height, width, component count.
    header = jpeg.index(b"\xff\xc0")
    assert struct.unpack_from(">BHHB", jpeg, header + 4) == (8, 480, 640, 3)
    assert b"\xff\xda" in jpeg[header:]
    return jpeg


def check_observer(url, identity):
    with MetricsUiConnection(url) as view:
        view.send_json({"type": "register", "role": "observer"})
        reply = view.recv_json()
        assert reply["type"] == "ack" and reply["payload"] == "registered as observer"
        view.send_json({"type": "lab_view"})
        before = view.recv_json()["payload"]
        assert before["frameIdentity"] == identity and not before["playing"]
        assert before["classification"] == "non-sensor" and "sensor" not in before
        for request in (
            {"type": "register", "role": "agent"},
            {"type": "play_game_command", "commandId": "step", "payload": {"frames": 1}},
        ):
            view.send_json(request)
            error = view.recv_json()
            assert error["type"] == "error" and error["payload"]["code"] == "invalid_request"
        view.send_json({"type": "lab_view"})
        after = view.recv_json()["payload"]
        assert after == before, "Rejected observer writes must preserve the paused world"


def check_stream(url):
    agent = MetricsUiWsClient(url)
    agent.command({"type": "pause"}, wait_for_frontend_ack=True)
    identity = agent.play_game_command("reset", {})["payload"]["result"]
    assert identity["gameId"] == "chase" and identity["frameIndex"] == 0
    check_observer(url, identity)

    options = {"cameraMode": "vga", "quality": 0.9, "device": "pi4-busy", "maxRateHz": 30}
    profile = agent.play_game_query("camera-profile", options)
    latency = profile["modelLatencyUs"]
    assert latency > 0 and profile["scheduledHz"] < options["maxRateHz"]
    capture = agent.play_game_query("atomic-evaluation-capture", options)
    assert capture["frameIdentity"] == identity
    assert capture["evaluator"]["classification"] == "non-sensor"
    initial = image(capture)
    # A request can change the camera without advancing the simulation or
    # altering the next subscriber's default. Keep the wire image schema.
    photo = {**options, "rendering": "picar"}
    assert agent.play_game_query("camera-profile", photo)["rendering"] == "picar"
    exposed = agent.play_game_query("atomic-evaluation-capture", photo)
    assert exposed["frameIdentity"] == identity
    assert image(exposed, large=False) != initial
    with MetricsUiConnection(url) as camera:
        camera.send_json({"type": "register", "role": "agent"})
        agent.wait_for_registration(camera, time.monotonic() + 5)
        camera.send_json({"type": "play_camera_stream_subscribe", **photo})
        first = camera.recv_json(timeout_s=5)["payload"]["frame"]
        assert first["frameIdentity"] == identity and first["sensor"] == exposed["sensor"]

    with MetricsUiConnection(url) as camera:
        camera.send_json({"type": "register", "role": "agent"})
        agent.wait_for_registration(camera, time.monotonic() + 5)
        camera.send_json({"type": "play_camera_stream_subscribe", **options})
        reply = camera.recv_json()
        assert reply["type"] == "play_camera_stream_result"
        subscription = reply["payload"]
        assert subscription["event"] == "subscribed"

        def feedback(frame, expected_identity, sequence):
            assert frame["subscriptionId"] == subscription["subscriptionId"]
            assert (frame["actorId"], frame["cameraId"]) == ("chaser", "front_camera")
            assert frame["frameIdentity"] == expected_identity
            assert frame["appliedCommandSequence"] == sequence
            assert frame["publishedAtUs"] - frame["sourceTimestampUs"] >= latency
            return image(frame)

        previous = feedback(subscription["frame"], identity, 0)
        assert previous == initial, "Subscription changed the paused camera image"
        # Keep the host paused between feedback frames. No wall-clock polling.
        for sequence, steering in enumerate((0.3, -0.3), start=1):
            command = {"motion": "forward", "steering": steering}
            ack = agent.play_game_command("set-chaser-input", command)["payload"]["result"]
            assert ack["commandSequence"] == sequence
            assert ack["effectiveFrameIndex"] == identity["frameIndex"] + 1
            stepped = agent.play_game_command("step", {"frames": 6})["payload"]["result"]
            assert stepped == {**identity, "frameIndex": identity["frameIndex"] + 6}
            identity = stepped
            update = camera.recv_json(timeout_s=5)
            assert update["type"] == "play_camera_stream_frame"
            jpeg = feedback(update["payload"], identity, sequence)
            assert jpeg != previous, "Camera repeated a stale image after motion"
            assert update["payload"]["droppedFrameCount"] > 0
            previous = jpeg
        print(f"Studio VGA {len(initial)} JPEG bytes, {latency} us modeled delay, "
              f"frame {identity['frameIndex']}, applied sequence {sequence}")


def main(server, *prefix):
    with socket.socket() as reservation:
        reservation.bind(("127.0.0.1", 0))
        port = reservation.getsockname()[1]
    url = f"ws://127.0.0.1:{port}/ws/control"
    args = [server.resolve(strict=True), *prefix, "--port", str(port), "--config", NATIVE / "maps/studio.json"]
    with subprocess.Popen(args, stdout=subprocess.PIPE, text=True) as host:
        try:
            ready, _, _ = select.select([host.stdout], [], [], 10)
            if not ready or host.stdout.readline().strip() != f"CHASE_UI_WS_URL={url}":
                raise RuntimeError("Native host did not announce the expected loopback endpoint")
            check_stream(url)
        finally:
            host.terminate()
            try:
                host.wait(timeout=5)
            except subprocess.TimeoutExpired:
                host.kill()
                raise
        assert host.returncode == 0, "Native host failed during shutdown"


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("The stream test requires enabled assertions")
    main(Path(sys.argv[1]), *sys.argv[2:])
