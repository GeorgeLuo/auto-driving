# Camera modes and Pi 4 timing

Run the native server with a default profile, print a budget without
opening a socket, or render a single camera sample. Start in the repository
root after [building](../README.md#build-and-run).

```sh
sim=simulator/native/build/automa-native-sim
"$sim" --camera-profile --camera-mode vga --device pi4
"$sim" --camera-mode wide --render sample.jpg
"$sim" --port 5064 --camera-mode qvga --device pi4-busy
```

A new server defaults to `native`, VGA and JPEG quality 0.8. Use
`cameraMode`, `device` and `quality` in the payload of
`atomic-evaluation-capture` or `camera-profile`, or at the top level of
`play_camera_stream_subscribe`. The request overrides the server defaults.
The existing numeric `width` (80–640) and `height` (60–480) fields remain
available. Omit `cameraMode` when specifying dimensions. The vertical field
of view is unchanged. A wider aspect samples a wider horizontal field, with
no stretching. An agent explicitly requesting a size continues to receive it.

## Resource model

These are **scenario assumptions** for estimating the cost of a front
camera pipeline on a Raspberry Pi 4. They have no on-board calibration.
The native simulator still computes physics and pixels on its host CPU.
There is no ARM instruction emulation, OS scheduler, thermal model,
measured ISP pipeline, inference workload or physical device access.
Select `native` for unmodified capture delivery.

| Assumption | `pi4` | `pi4-busy` |
| --- | ---: | ---: |
| Cores available before other work | 4 | 4 |
| Clock in MHz | 1500 | 1000 |
| Other work in core equivalents | 2 | 3.5 |
| Copy bandwidth available in decimal MB/s | 1200 | 600 |
| Link budget in Mbit/s | 20 | 10 |

An exposure occupies one pipeline until transmission completes. Each stage
rounds up to integer microseconds. For P pixels and integer JPEG quality Q
(40–90), let J = 700 + ceil(3 × Q × P / 1000) estimated encoded bytes and
W = 640 + 4 × ceil(J / 3) estimated bytes including framing and base64.

- Exposure and readout take 5000 µs + ceil(P / 90) µs.
- Two RGB buffers, JPEG and framed bytes occupy 6P + J + W bytes. Copy
  traffic of 12P + 2J + W bytes is divided by the available MB/s.
- Encoding costs 120 cycles/pixel on at most one core. Divide cycles by
  MHz × min(1, 4 − other core equivalents).
- Transmission takes ceil(8W / link Mbit/s) µs. The real JPEG length can
  differ with image content. Timing deliberately uses the fixed estimate.

For a requested 1–30 Hz, round 1,000,000 / Hz to the nearest µs. Each
capture reserves ceil(total µs / period µs) slots. Use the
`camera-profile` query with the same options and `maxRateHz` as a stream to
retrieve the terms, latency and scheduled rate as **non-sensor** data.

| Mode | Pixels | Pi 4 ms | Scheduled Hz | Busy ms | Busy Hz |
| --- | ---: | ---: | ---: | ---: | ---: |
| `qqvga` | 160×120 | 10.046 | 30 | 16.413 | 30 |
| `qvga` | 320×240 | 23.281 | 30 | 46.852 | 15 |
| `wide` | 640×360 | 58.575 | 15 | 128.021 | 7.5 |
| `vga` | 640×480 | 76.222 | 10 | 168.605 | 5 |

The table is calculated at 30 Hz and quality 0.8. It describes modeled
service time. Measure the actual capture-to-publication interval using
`publishedAtUs - sourceTimestampUs` on each stream envelope.

## Clock and load

Live network delivery and the desktop front view use a monotonic clock.
The server holds at most one delayed frame per subscription. One-shot
queries and the first subscription frame wait on the caller's connection,
outside the world lock. Continuous delivery never sleeps for device time
in the shared rendering loop. It publishes only after both the estimate
and actual rendering have completed. Slow rendering, polling, other clients
and socket backpressure can reduce throughput. Each subscriber gets its own
modeled budget. `droppedFrameCount` includes reserved busy slots for which
intermediate simulation frames existed and socket backpressure. It does
not count every unsampled physics tick. A reset ends the old stream.
No delay is injected into vehicle actuation or the physics integrator.

A [player recording](trial.md) samples in simulated time, with stride rounded
up to whole physics ticks. The saved source and earliest availability times
are model times in microseconds. They are distinct from wall-clock latency
and from the time at which a player looked at the screen. Single JPEG output,
benchmarks and offline exports run without sleeping.
