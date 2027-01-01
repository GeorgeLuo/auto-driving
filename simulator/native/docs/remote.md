# A remote simulation and a local view

One process owns the vehicle, clock and map. A second process can render
the scene on another machine using the same version of Chase Lab and
assets. Either process can run without the other. The app can also host
a simulation with `--listen` and show it in the same window.

Start the host in the repository root. Choose an unused loopback port.

```sh
build=simulator/native/build
"$build/automa-native-sim" --port 5064 --config simulator/native/maps/studio.json
```

With the [packaged app](lab.md#research-without-a-source-checkout),
`"$app" automa-native-sim --port 5064` runs the same host using the bundled
default map. Pass `--config` to select a different map. For example, on
macOS Studio is at `Chase Lab.app/Contents/Resources/maps/studio.json`.

In another terminal on the viewing machine, set
[`app` to the executable](lab.md#install-and-launch) and run

```sh
"$app" --connect 5064
```

The same commands work as two processes on one machine. For a distant
host, use an already authorized private forward from the viewer's loopback
port to the host's loopback port. Pass the **local** forwarded port to
`--connect` and the agent. No port is exposed on external interfaces.
There is no built-in forwarding, authentication, encryption or discovery.
Use only trusted endpoints, clients and local users. Any client that can
reach the service can open a new agent connection with command authority
and access explicit evaluation queries. Role separation prevents accidental
writes through a view connection. It is not an access control boundary.

## What crosses the connection

The viewer registers as `observer` at
`ws://127.0.0.1:5064/ws/control`. It requests `lab_view` with its known
epoch and configuration revision. The host returns a `lab_view_result`
marked `non-sensor`. The initial frame and each new epoch or revision
carry the active scene document. Other replies carry pose, applied
actuation, sequence, timing and contact state. The host does not render or
encode a video for this connection. Scene geometry and materials are
resolved against the viewer's own installed catalog. Keep the builds
matched. There is no asset synchronization or content negotiation.

For scenes with [object motion](object-motion.md), every observer reply
includes `objectMotion` with the complete ordered placements and latches,
even when settings have stayed the same. This lets a viewer join after an
impact or skip frames. The camera stream never includes this state.

Only one request can be outstanding. Polling is capped at 30 Hz and can
be slower depending on the network and local event loop. **RTT** measures
the observer request through reply receipt on one clock, excluding display
and rendering. Click **Details** or press I to see RTT, the latest
received step and the rendered image step separately. Frames can be skipped. The client never integrates
its own physics, interpolates a pose or replays missed observations. The
known-floor overlay therefore reflects only locally observed poses. The
front display is a local reconstruction, independent of the JPEG stream
seen by an agent. Press V to change the front display size and C to change
angles. M and Z only affect the map. Esc closes the client. A timeout or
disconnect stops the viewer without modifying the server.

## Control from a program

For an offline policy, prefer [lockstep drives](lockstep.md). They need no
server or port and keep evaluator data off the connection.

Use the existing Chase WebSocket contract for local and remote agents.
The following messages are sent one per UTF-8 text frame. Supply a unique
`request_id` per request and dispatch replies by ID. Stream events can
arrive between replies. The server accepts bounded JSON messages up to
1 MiB. A read-only observer cannot send these commands.

```json
{"type":"register","role":"agent","request_id":"a"}
{"type":"pause","request_id":"b"}
{"type":"play_game_command","commandId":"reset","payload":{},"request_id":"c"}
{"type":"play_camera_stream_subscribe","cameraMode":"qvga","device":"pi4","quality":0.8,"maxRateHz":30,"dropPolicy":"latest-frame","request_id":"d"}
```

Wait for each ack and then the subscription's
`play_camera_stream_result.payload.frame`. Feed **only**
`frame.sensor.image` to image processing. Its `dataUrl` encodes a JPEG.
For example, steer toward the brighter half of the lower third. Track
`frameIdentity`, `simulationTimeSeconds` and `appliedCommandSequence`
outside the image processing function to align feedback with actuation.
For a steering result of 0.12 send

```json
{"type":"play_game_command","commandId":"set-chaser-input","payload":{"motion":"forward","steering":0.12,"throttle":0.72},"request_id":"e"}
{"type":"play_game_command","commandId":"step","payload":{"frames":4},"request_id":"f"}
```

Wait for the input ack before stepping. Its `payload.result` gives the
`commandSequence` and `effectiveFrameIndex` of the command. Use normalized
steering from −1 (right) to +1 (left), throttle from 0 to 1, and motion
`forward`, `reverse` or `none`. A command replaces the previous request
and remains in effect until replaced or reset. The sequence denotes a
processed target. With motor lag or the RC model, motion may follow later.

For each next `play_camera_stream_frame.payload`, check the subscription,
epoch, advancing frame index and applied sequence. Compute a fresh command
from the returned JPEG and repeat. A fixed four-step loop at 60 Hz advances
66.67 ms per decision independent of socket delay. For real-time operation
send `play` instead of explicit steps and handle older frames and drops.
Use `play_camera_stream_unsubscribe` with the returned `subscriptionId` to
end. A reset ends a subscription with `session_changed`. Re-subscribe in
the new epoch. See [camera timing](camera.md) for presets and delivery
limits. Use one command writer per run. The dashboard, recorded evaluator
labels and explicit `native-state` query are for human inspection or scoring.
Do not supply these to the policy.

### Run a closed loop

The following example uses the project's Python environment from the
repository root and a dedicated native server at the local port above.
It pauses and resets that simulation. The controller sees just the JPEG.
The outer loop checks the feedback clock and the command sequence on a
separate connection. This brightness heuristic demonstrates the protocol
and makes no obstacle-avoidance guarantee.

```python
import base64
from io import BytesIO
import time

from PIL import Image
from implementations.vehicle.chase_sim.metrics_ws import MetricsUiConnection, MetricsUiWsClient


def decide(image):
    jpeg = base64.b64decode(image["dataUrl"].split(",", 1)[1], validate=True)
    with Image.open(BytesIO(jpeg)) as view:
        road = view.crop((0, view.height * 2 // 3, view.width, view.height))
        halves = road.convert("L").resize((2, 1))
        steering = (halves.getpixel((0, 0)) - halves.getpixel((1, 0))) / 255
    return {"motion": "forward", "steering": steering, "throttle": 0.72}


url = "ws://127.0.0.1:5064/ws/control"
agent = MetricsUiWsClient(url)
if agent.get_state().get("backend") != "native":
    raise RuntimeError("Expected a native Chase simulator")
agent.command({"type": "pause"}, wait_for_frontend_ack=True)
agent.play_game_command("reset", {})
with MetricsUiConnection(url) as camera:
    camera.send_json({"type": "register", "role": "agent", "request_id": "register"})
    agent.wait_for_registration(camera, time.monotonic() + 5)
    camera.send_json({"type": "play_camera_stream_subscribe", "request_id": "front",
                      "cameraMode": "qvga", "device": "pi4", "maxRateHz": 30})
    frame = camera.recv_json(timeout_s=5)["payload"]["frame"]
    epoch = frame["frameIdentity"]["simulationEpoch"]
    try:
        for _ in range(16):
            command = decide(frame["sensor"]["image"])
            ack = agent.play_game_command("set-chaser-input", command)["payload"]["result"]
            agent.play_game_command("step", {"frames": 4})
            frame = camera.recv_json(timeout_s=5)["payload"]
            if (frame["frameIdentity"]["simulationEpoch"] != epoch
                    or frame["frameIdentity"]["frameIndex"] != ack["effectiveFrameIndex"] + 3
                    or frame["appliedCommandSequence"] != ack["commandSequence"]):
                raise RuntimeError("Unexpected feedback")
            print(frame["simulationTimeSeconds"], command["steering"])
    finally:
        agent.play_game_command("set-chaser-input", {"motion": "none"})
```

Closing the camera connection releases its subscription. The example
leaves the simulation paused. Reset and resume it for autonomous play.

## Automa and its viewers

Use the same loopback URL with either `--listen` or the standalone server
and optional `--connect` viewer. From the repository root in the project's
Python environment, with a fresh local simulator and unused host name, run

```sh
url=ws://127.0.0.1:5064/ws/control
./cli/automa vehicles discover --provider chase-sim --url "$url"
./cli/automa hosts create --name studio --provider chase-sim --url "$url"
./cli/automa hosts run --name studio --num-decisions 16 --observe-only --record
./cli/automa hosts status --name studio --long
```

The host runs in the background. During a run, open either the viewer for
this host or the general viewer in a second terminal.

```sh
./cli/automa hosts viewer --name studio
# Or, for the general viewer
./cli/automa
```

After the observation run completes, stop that run and run with control
application enabled. Keep the simulator open while a host is attached.

```sh
./cli/automa hosts stop --name studio
./cli/automa hosts run --name studio --num-decisions 16 --record
./cli/automa hosts status --name studio --long
```

When finished, interrupt the viewers, then stop and remove the temporary
host after saving any recordings you want to retain.

```sh
./cli/automa hosts stop --name studio
./cli/automa hosts delete --name studio
```

The existing Chase adapter requests VGA for its camera. This takes
precedence over a server's default image size. Its positive steering
convention is the opposite of the raw Chase wire convention. Use the
adapter's normal action API without an extra sign flip.

The existing adapter decodes one WebSocket text frame as a complete JSON
message. A detailed VGA capture can exceed 64 KiB after base64 encoding.
The [native build](../cmake/websocket.cmake) raises the pinned IXWebSocket
send threshold to the server's 1 MiB message limit in a build-local copy.
This preserves the requested image size and JPEG quality without changing
the client or the original dependency sources.

When CMake finds Python 3.11 or newer, CTest runs a
[loopback check](../tests/stream.py) using the existing Chase transport
and the Python standard library. It checks a large VGA capture, a timed
camera stream, applied sequence numbers and rejected observer writes.
Run it after building the server.

```sh
ctest --test-dir simulator/native/build -R '^native_sim_stream$' --output-on-failure
```
