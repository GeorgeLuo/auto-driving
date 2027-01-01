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

A new server defaults to `native`, VGA, standard rendering and JPEG quality
0.8. Use `cameraMode`, `device`, [`rendering`](#picar-rendering) and `quality` in the payload of
`atomic-evaluation-capture` or `camera-profile`, or at the top level of
`play_camera_stream_subscribe`. The request overrides the server defaults.
The existing numeric `width` (80–640) and `height` (60–480) fields remain
available. Omit `cameraMode` when specifying dimensions. The default lens
keeps its vertical field of view as the aspect ratio changes. The optional
equidistant lens keeps its horizontal field instead.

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

## PiCar rendering

Select **Options → Car + video → Rendering → PiCar** in [Chase Lab](lab.md)
to approximate an indoor PiCar camera. For a wide, low-light example, try
Room 06 with **Lens → PiCar 119**, **Lighting → Dim**, **640 × 480** and
**JPEG quality → 75**. In a drive, press **1** for the front view, **P**
to pause and **G** to switch back and forth at the same pose. The default
is **Standard**. This switch affects image formation only. It preserves
the map's camera position, projection and physics.

| Where | Selection |
| --- | --- |
| Headless server, single JPEG, tour or benchmark | `--camera-rendering picar` |
| Chase Lab, including `--replay` and `--listen` | `--camera-rendering picar` |
| One capture or stream | `"rendering": "picar"` beside `quality` in the request |
| [Episodes](trial.md) | `native-sim-trial export TAPE OUT --camera-rendering picar` |
| [Ghost comparison](ghost.md) | `--camera-rendering picar` |
| Dataset spec | `"rendering": "picar"` under `capture` |
| [Lockstep drive](lockstep.md) or [map check](check.md) | `--camera-rendering picar` |

Use `standard` to override a server default or `picar-v1` for the original
PiCar surfaces and lighting. Both PiCar modes use the same exposure,
sensor processing and camera calibration. **G** switches between Standard
and the last PiCar mode selected. The non-sensor `camera-profile` report
includes `rendering` for PiCar and `surfaceVersion: 2` for detailed surfaces.
The agent receives the usual front JPEG, with no new image fields. Starting a
server directly lets existing clients use the mode without a client flag.

Two independent scene settings complete the look. Both are optional, belong
to the map document and travel with a tape.

- `camera.fisheyeFovDegrees` (40–170, or 0 to disable) gives the
  horizontal field of a centred equidistant lens. The vertical field is
  the horizontal field times height divided by width, capped at 180°.
  A ray beyond the forward hemisphere falls outside the image circle.
  This overrides the map's vertical field and barrel distortion in all
  renderings. Leave it unset to preserve the original calibration. The
  Room 06 photo fitter supports only the original projection.
- `map.light.lux` (1–100000, default 300) models illuminance at a white
  surface. It limits how much PiCar can brighten a dark scene. Standard
  rendering ignores it.

To compare the two in a dim room with the wide lens, run the following.

```sh
python3 - <<'PY'
import json
scene = json.load(open("simulator/native/maps/room-run6.json"))
scene["map"]["light"]["lux"] = 20
scene["camera"]["fisheyeFovDegrees"] = 119
json.dump(scene, open("dim-room.json", "w"))
PY
"$sim" --config dim-room.json --render standard.jpg
"$sim" --config dim-room.json --render picar.jpg --camera-rendering picar
```

### Image model

1. Trace rays through the selected lens and refine up to a quarter of the
   pixels at high-contrast edges. Draw the [construction details](#surfaces-and-light)
   of each object, such as casters, zips and door moldings.
2. Evaluate each surface at the size of its pixel. Convert authored colors
   to linear light, with extra range for emitters such as lamps and windows.
3. Light it with the map's lamps and the room around it. Nearby objects
   block light and return some in their own color.
4. Model optical softness and glare, then meter the image. Limit the gain
   using the scene's illuminance.
5. Apply the vignette, color falloff, signal-dependent noise, tone curve,
   denoising and sharpening. Encode at the requested JPEG quality.

This approximation draws on a small sample of indoor JPEGs under bright
and dim lighting. The 119° lens is an estimate. The response uses a fixed
color model and meters each frame independently. It omits gradual exposure
adaptation, motion blur and rolling shutter. Scene materials, camera
mounting and lighting still matter. Validate policies using physical camera
data before drawing hardware conclusions.

For the same settings, assets, build and JPEG codec, repeating a simulated
step yields the same bytes across renderer worker counts. The map's
`materials.seed` and the step index select the noise pattern. A new step
changes the noise even at rest. Player episodes keep one rendering for the
entire recording. A command tape can be re-rendered with any mode.

### Surfaces and light

The current `picar` mode gives materials a finish, such as wood grain along the longest
side of a part, stitched leather, taped cartons, brick with recessed mortar,
saw-cut concrete and standing carpet pile. Detail fades out as it becomes
smaller than a pixel. Pile, seams and scratches are drawn into the surface.
They do not change its outline.

Objects can carry small `details` that only these images show. They never
add collision. Some replace a simple part, for example twin wheels in
place of a plain caster. A [geometry test](../tests/photograph.cpp)
samples the lower 0.26 U of the bundled objects in both directions.
It checks that details stay near a solid or Standard part (0.0125 U
tolerance), and that redrawn parts still cover the obstacle (0.06 U
tolerance). The slalom base retains its 0.38 U diameter. These checks
allow small trim differences and approximate shapes. Collision, survey
and evaluation use the same physical solids in every rendering.

The surrounding light is an estimate. It treats nearby parts as boxes, adds
one bounce of their base color and ignores light that bounces further. The
ceiling is a plane at the top of the tallest part. Polished floors and
furniture reflect a blurred copy of the scene at a quarter of the
resolution. Reflected objects show their plain color without texture.

Patterns, details, occlusion and shadows follow the placement of their
object. The pattern of the floor stays with the floor. The renderer
prepares its lights and occluders again whenever the map changes, which
took 1 to 3.5 ms in the bundled maps. This work also runs after
[an impact displaces a prop](object-motion.md).

See [extension points](../README.md#native-layout-and-extension-points) to author a
finish or details.

The [extra host work](rendering-performance.md#picar-rendering) can reduce
actual camera throughput. The Pi 4 timing estimate above stays the same
for all renderings. Watch mode renders its own local preview. Pressing
**G** there leaves the host and agent stream unchanged.
