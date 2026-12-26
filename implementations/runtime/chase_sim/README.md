# Chase camera cadence

For [setup](../../../README.md#setup) and a passive run, follow the
[simulator-to-perception guide](../../../docs/reference/cli-simulator-perception-journey.md).
The Chase host uses the same camera stream protocol with Metrics UI and the
[native simulator](../../../simulator/native/README.md).

## Capture and frame selection

The simulator must advertise `protocol.cameraStream.supported`. The host
sends `play_camera_stream_subscribe` for 640×480 JPEG frames at quality 0.8,
with `latest-frame` delivery and a maximum rate of 30 Hz. Simulation and
rendering determine the actual rate.

The [shared frame loop](../../../autonomy/runtime/frame_loop.py) holds one
active decision and one waiting capture. A newer capture replaces a waiting
one. The receiver checks identity, timestamp, MIME type and image headers
without decoding RGB pixels. Only the selected capture needs decoding and a
state check. Inspection and recording can reuse the cached JPEG.

- `frames_received` counts distinct captures accepted by the frame loop.
- `frames_dropped` counts waiting captures replaced before processing.
  Unrequested frames and intentional discards on halt or stop are excluded.

Counters accumulate over the host process. Run summaries show the change
during the run. A slow plugin can increase the drop count without building
a backlog.

## Session and timing

Subscription validates a passive preservation receipt. A state request on
the same socket checks the scenario and control source before a selected
capture enters perception. Manual and observe-only modes preserve the
operator's control source. Autonomy establishes its baseline after acquiring
WebSocket control. The subscription itself never acquires control.

Identity, scenario or simulation epoch changes end the run, as do unexpected
control-source changes, malformed replies and transport failures. Pausing
playback keeps the subscription open. A playing game that stops producing
frames fails after the capture timeout. Deadlines cover sending and waiting,
and stopping interrupts either operation.

`captured_at_ms` estimates capture time on the runtime clock. Delivery and time
in the waiting slot count toward frame age. The stream clock is anchored to
subscription startup. One-shot atomic reads use the request start time and
require a passive preservation receipt.

## Viewer and recording

`hosts viewer` targets 30 Hz. A terminal `plugins stream` shares its observation
read with its local view at the requested refresh interval. The run monitor
polls status and exports recordings separately at a target of 10 Hz.

The viewer reads one `/host/observation/transaction` for Perception, Memory
and Action. An unchanged report with a cached JPEG can return HTTP 304 for a
matching `If-None-Match`. A change in health changes the `ETag`. Without a
report the host returns HTTP 503. If a report exists but its image is missing
or cannot be encoded, the response keeps the report and sets `image_error`.
The viewer reads telemetry separately for the accepted decision.
