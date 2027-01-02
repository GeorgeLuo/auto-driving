# Native Chase prototype

A C++17 simulator for Automa's existing `chase-sim` vehicle adapter. It runs
without Chrome, Node, or a Metrics UI checkout. Select it with
`--backend native`. The default backend is Metrics UI.

## Chase Lab desktop

[Chase Lab](docs/lab.md) is an optional desktop app built on this simulator.
Drive with WASD, try a 45-second survey sprint or replay the same inputs
with different [motor lag and floor settings](docs/fidelity.md).
Use F1 or / to open **Controls**. Press I for details or T for a motion
trace. Tab switches between track and car settings in Options. Click the
pen or press **F2** to annotate the current view and export a reproducible
[feedback report](docs/feedback.md). The default server build runs without SDL.

| Experiment | Starting point |
| --- | --- |
| Check a close pass beside a post or under a desk | [Ground truth close-up](docs/lab.md#reading-the-drive) and [clearance](docs/rc.md#round-posts-and-clearance) |
| Compare acceleration, coasting, braking and steering response | [RC dynamics](docs/rc.md) and [repeatable drives](docs/replay.md) |
| Compare a collision with a loose prop and the same prop held fixed | [Object motion](docs/object-motion.md) and [replay](docs/replay.md) |
| Measure point lights, occlusion and materials in a furnished room | [Studio](docs/studio.md) |
| Vary front resolution and estimated Pi 4 capture latency | [Camera profiles](docs/camera.md) |
| Approximate the indoor PiCar front camera | [PiCar rendering](docs/camera.md#picar-rendering) |
| Make a map of your own with a program or on a plan, and vary one thing in it | [Maps](docs/maps.md) |
| Find out which maps work under which conditions, and what the front camera sees first | [Map checks](docs/check.md) |
| Drive from camera images in a repeatable offline loop, and vary maps by seed | [Lockstep drives](docs/lockstep.md) |
| Run two camera-only policies from the same starts and see where they differ | [Policy comparison](docs/compare.md) |
| Inspect both reconstructed camera views at the first different command | [Comparison testbench](docs/testbench.md) |
| Run a separate host, render locally or control the car from a program | [Remote view and Automa](docs/remote.md) |
| Record player examples or compare two policies at a moving decision | [Episodes and forks](docs/trial.md) |
| Play a bounded interval of a recorded drive or Automa run | [Decision inspector](docs/inspect.md) |
| Replay timestamped PiRacer commands and compare held-out observations | [Ghost replay](docs/ghost.md) |

On macOS, open the **Native simulator** workflow run for the PR and
download the **Chase-Lab-macOS** artifact. The suffix identifies the
build architecture (`ARM64` for Apple silicon or `X64` for Intel). Each
run builds for one architecture. Extract the download and `Chase-Lab.zip`,
then open **Chase Lab.app**. The outer download also includes two synthetic
feedback screenshots. Keep the app intact when moving it. The
[packaged commands](docs/lab.md#research-without-a-source-checkout)
also run a headless host, verify recordings, compare decisions and replay
ghosts without a source checkout. The build uses an ad-hoc signature for
local use and has no Apple notarization.
If the architecture differs or macOS blocks a downloaded app, build it
locally from the repository root.

```sh
brew install cmake jpeg-turbo
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release \
  -DNATIVE_SIM_LAB=ON -DCMAKE_PREFIX_PATH="$(brew --prefix jpeg-turbo)"
cmake --build simulator/native/build --target chase-lab --parallel 2
open "simulator/native/build/Chase Lab.app"
```

For the macOS app, CMake downloads the SDL 2.32.4 release source and
links it statically. Feedback PNGs use system zlib. No SDL installation is needed at launch. To supply
an unpacked copy when building offline, set
`-DFETCHCONTENT_SOURCE_DIR_LAB_SDL=/path/to/SDL2-2.32.4` along with the
[other source directories](#build-and-run).

On Linux, install `libsdl2-dev` (SDL 2.0.18+) and `zlib1g-dev` (zlib 1.2.9+)
alongside the build dependencies below. Enable `-DNATIVE_SIM_LAB=ON`, build `chase-lab` and launch
`simulator/native/build/chase-lab`. The [desktop guide](docs/lab.md)
covers controls, portability, [replay](docs/replay.md) and [survey
measurements](docs/survey.md). You can build and run the app without
Python.

## Build and run

Complete the [Python setup](../../README.md#setup) for the CLI. Building
the simulator requires CMake 3.24+, a C++17 compiler and libjpeg development
files. On macOS use `brew install cmake jpeg-turbo`. On Debian or Ubuntu
the JPEG development package is `libjpeg-dev`.
The first configure downloads hash-pinned IXWebSocket and nlohmann/json sources.
For an offline build, point `FETCHCONTENT_SOURCE_DIR_IXWEBSOCKET` and
`FETCHCONTENT_SOURCE_DIR_JSON` at existing source copies. The glTF and image
loaders use the pinned headers in `third_party/`.

Run all shell commands in this guide from the repository root.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build -j 4
./cli/automa simulators create --backend native
```

If JPEG is not found on Apple Silicon, add `-DCMAKE_PREFIX_PATH=/opt/homebrew`
to the configure command. The simulator runs on the first free port from
5051 through 5099. Replace the example URL with the one printed by
`simulators create`.

```sh
sim_url=http://127.0.0.1:5051/
./cli/automa simulators status --long
./cli/automa hosts create --name native --provider chase-sim --url "$sim_url"
./cli/automa hosts run --name native --observe-only --num-decisions 10
./cli/automa hosts status --name native --long
```

The run command can return before all ten decisions finish. Check status
again for completion. Omit `--observe-only` to let the host control the
simulated vehicle. The [Chase camera stream](../../implementations/runtime/chase_sim/README.md)
uses the same protocol on either backend.

`frontend connected` means the simulator answers at `/ws/control`. The HTTP
URL identifies the vehicle. The native simulator serves no dashboard.
Use `./cli/automa hosts viewer --name native` to open Automa's viewer.

When finished with the examples, stop the run and delete the host before
deleting the simulator. Host deletion removes local host data, including
the releases used for replay.

```sh
./cli/automa hosts stop --name native
./cli/automa hosts delete --name native
./cli/automa simulators delete --url "$sim_url"
```

## Maps, materials, and runtime changes

[Make your own map](docs/maps.md) from an empty room, with a program or in
Chase Lab, or copy [the default map](maps/chaser-depth-obstacles.json).
Pass the file to `--config` at startup. The [showcase](maps/showcase.json)
demonstrates named instances, color and material overrides, and two lights.

```sh
./cli/automa simulators create --backend native --config simulator/native/maps/showcase.json
```

Give each map its own `scenarioId`. One chaser starts at `spawn` in Chase
world units (roughly metres). `headingRadians` is `atan2(z, x)`, with
`-pi/2` facing north. The [rounded body](docs/rc.md#round-posts-and-clearance)
rotates with the chaser. The map perimeter is solid. A `boundary` box
also stops the car at its visible inner face. Changing camera height
can change whether the rig fits through an opening.

| Setting | What to change |
| --- | --- |
| `map.instances` | Place an [object](assets/objects/) by `id`, `asset` (filename stem), `x`, `z` and `rotationRadians`. Use up to 1,000 instances and obstacles combined. |
| `material` or `color` on an instance | Apply one named material to every part, or replace the base RGB color and retain the texture. |
| `motion` on an instance | Set `massKg` and `friction` for a [movable object](docs/object-motion.md). Unprofiled items stay fixed. |
| `fidelity` | Set [floor, delay, object motion and drive model](docs/fidelity.md) for a map or a `configure` patch. |
| `camera.fisheyeFovDegrees` | Optional horizontal equidistant lens angle. See [camera calibration](docs/camera.md#picar-rendering). |
| `map.floorMaterial` | Select a named floor material. |
| `materials` | Override `floor`, `obstacle` and `wall` RGB triples. Use `seed` and `textureScale` for floor and obstacle grain. |
| `map.light` | Set `ambient` (0–4) and 1–8 `directionals`. Each takes a direction with positive Y, intensity (0–4), shadow strength and softness (both 0–1). Optional `lux` sets the exposure of [PiCar rendering](docs/camera.md#picar-rendering). |

[All fields](docs/maps.md#fields) have their limits, units and defaults in
one table. The loader checks exactly these. It reports unknown, missing and
impossible values by their place, and never fills in or corrects one.

The Python client can configure a running simulator. Use the port in the
simulator URL. The following Python examples share a session.

```python
from implementations.vehicle.chase_sim.metrics_ws import MetricsUiWsClient

sim = MetricsUiWsClient("ws://127.0.0.1:5051/ws/control")
receipt = sim.play_game_command("configure", {
    "vehicle": {"speedUnitsPerFrame": 0.05, "wheelbase": 0.46},
    "camera": {"height": 0.18, "verticalFovDegrees": 65},
    "materials": {"floor": [190, 180, 160], "seed": 7},
})
print(receipt["payload"]["result"])
print(sim.play_game_query("native-state"))
```

While playing, configuration patches merge and apply before the next
physics step. The acknowledgment gives the configuration revision and
effective frame index. Images carry that revision. Changes preserve pose
and epoch. Invalid patches leave the current and pending settings intact.

While paused, changes apply immediately. Use an atomic capture to see the
revised camera image. Observation never advances the simulation, and
the stream publishes when the frame index advances.

Pause the simulator before replacing the map or stepping through a fixed
number of frames.

```python
import json
sim.command({"type": "pause"}, wait_for_frontend_ack=True)
with open("simulator/native/maps/chaser-depth-obstacles.json") as source:
    sim.play_game_command("load-map", json.load(source))
sim.play_game_command("set-chaser-input", {"motion": "forward", "steering": 0.25})
sim.play_game_command("step", {"frames": 60})
capture = sim.play_game_query("atomic-evaluation-capture")
sim.play()
```

`load-map` resets pose, input and frame count, creates a new epoch and
leaves playback paused. `reset` keeps the current map and play/pause mode.
Both end active camera subscriptions. Start a new host run afterwards.
Reserve `native-state` for debugging and evaluation.

## Translation and fidelity

The starting point for Ideal steering, the default layout and the camera
mount was Metrics UI commit `0854fd07030ac42fb82dd04f20e66384ed71df58`.
See the [MIT license](METRICS-UI-LICENSE) and original
[motion reference](tests/reference.json). The [native test](tests/core.cpp)
retains that fixture for free motion, checks stops against the rounded
chassis, and compares the reverse path relative to the revised stop.
Ideal steering also responds to travel shorter than 0.001 U.
Use the same build and assets to reproduce past contacts and camera frames.

The software renderer and the original GPU pipeline differ in shading,
sampling and color conversion. Camera and perception equivalence remain
unverified. Check [known visual differences](docs/room-run6-gaps.md)
before comparing experiments across backends.

The stream supports `latest-frame` JSON/base64 JPEG at up to 640×480 and
30 Hz. Slow readers can lose samples before encoding. Automa sends throttle
as a direction at fixed speed. Direct native commands also accept
`throttle` magnitude in `[0,1]`. Changing `fps` changes wall-clock speed
because `speedUnitsPerFrame` is measured per step.

## Native layout and extension points

CTest checks the [include rules](tests/include-graph.cmake).
Shared math and JSON types live in `src/core/`. Asset loaders belong in
`src/scene/`, vehicle dynamics in `src/physics/`, camera effects and JPEG
encoding in `src/sensor/`, and protocol changes in `src/server/`. Display,
survey and input replay live above those layers in `src/lab/`.

- **Map fields.** Describe each field of a scenario once, with its limits,
  unit, default and meaning, in [scenario.hpp](src/scene/scenario.hpp). The
  loader checks it, `native-sim-map fields` prints it and the
  [editor](docs/maps.md#edit-on-the-desktop) refuses values outside it. A test
  compares the default with a map that leaves the field out, and the table in
  the guide with the printed one.
- **Materials.** Give each [material](assets/materials.json) a unique name,
  RGB `baseColor` and `texture`. Choose `none`, `grain`, `carpet`, `cardboard`,
  `leather`, `wood`, `fabric` or `patterned_rug`. See [Studio](docs/studio.md)
  for the additional surface textures, lights and optical properties.
  Procedural textures accept
  a 32-bit unsigned `seed` and `scale` (0.01–100). For an image, use
  `{"kind":"image","file":"textures/label.png"}` relative to `assets/`.
  [PiCar rendering](docs/camera.md#surfaces-and-light) also reads an optional
  `finish` (`cardboard`, `concrete`, `paint`, `metal`, `plastic`, `laminate`,
  `quilt`, `leaf` or `pages`) and `gloss` (0–1). Without a `finish` it
  follows the texture kind. Standard rendering ignores both.
- **Objects.** Create `assets/objects/NAME.json` with a `visuals` array of
  boxes, cylinders, ellipsoids or strips. Give each part a material, XYZ
  dimensions (`width`, `height`, `depth`), base center and rotation.
  For furniture, set `collision` to `{"type":"parts","indices":[0,1,2]}`.
  List the structural visuals by increasing, zero-based index. The list
  must be nonempty. The loader uses the part offsets, rotations and
  heights to prepare [collision solids](docs/rc.md#round-posts-and-clearance).
  See the [office chair](assets/objects/office-chair.json). Simpler
  assets can use a centered full-height footprint in map units, such as
  `{"type":"box","width":0.5,"depth":0.4}` or the [slalom post's](assets/objects/slalom.json)
  `{"type":"circle","diameter":0.38}`. Use `null` for visual-only objects.
  An optional `details` array holds more parts of the same kind for
  PiCar rendering alone. List the visuals that they redraw by increasing
  index in `replaces`. Details add no collision. Keep them on the surface
  of the object, as the [photograph test](tests/photograph.cpp) requires.
- **Meshes.** Add a static `.gltf` or `.glb` to `assets/objects/`. Use
  uncompressed triangles, Y up, opaque base-color materials and
  `TEXCOORD_0` for textures. Override a glTF material with
  `"extras":{"nativeMaterial":"NAME"}`. Define the optional footprint
  as a box or circle under `asset.extras.collision`, as in the [tool case](assets/objects/tool-case.gltf).
- **Renderers.** Implement [Renderer](src/render/renderer.hpp) under
  `src/render/NAME/`. Provide a stable `id()`. Standard rendering returns
  row-major RGB with 255 as reference white on the
  [projection grid](src/core/overscan.hpp). For `projection.photographic`,
  trace the [lens rays](src/core/lens.hpp) at the requested size and return
  linear light with 1 as reference white, retaining highlight values above
  1. The optional equidistant lens uses the direct rays in both modes.
  Register the factory in [renderers.cpp](src/server/renderers.cpp) and
  launch the executable with `--renderer NAME`. CMake discovers the
  backend's `.cpp` files. The default is `software`. A backend may override
  `render_preview` to cancel obsolete display work. Agent captures, streams
  and recorded episodes always require complete renders.

## Verification and measurement

Set `AUTOMA_NATIVE_RENDER_WORKERS` before launch to compare runs at a
fixed worker count (1–256). The default is the hardware thread count,
falling back to one.

### Camera tour

The tour and the benchmark follow a constant-steering circuit. The default
starts at `spawn` with steering 0.57. To set a circuit without changing the
simulator's starting pose, add a top-level `tour` alongside `spawn`. This
example follows the showcase's 1.2 m circle.

```json
{ "tour": { "x": 1.2, "z": 0, "headingRadians": -1.5707963267948966, "steering": 0.57 } }
```

All four fields are required. Position, clearance and heading use the spawn
rules. Steering ranges from −1 to 1.

```sh
simulator/native/build/native-sim-tour simulator/native/maps/showcase.json simulator/native/build/tour/showcase
simulator/native/build/native-sim-tour simulator/native/maps/showcase-boxes.json simulator/native/build/tour/boxes
```

The default tour captures every third step of 420 at 640×480, writing
140 JPEGs. Use a fresh output directory. Optional positional arguments
set steps, capture interval, steering, width and height. Use `--x`, `--z`,
`--heading-radians` and `--steering` to override individual map values.

### Offline trajectory datasets (`native-sim-dataset`)

`native-sim-dataset` runs a JSON episode spec offline using `sim_protocol`.
It writes `config.json`, `trajectory.jsonl` and `images/NNNNNN.jpg`.

```sh
cmake --build simulator/native/build --target native-sim-dataset
simulator/native/build/native-sim-dataset \
  simulator/native/tools/dataset/example-spec.json /tmp/native-dataset-example
```

- **Control alignment** uses `frame_index = 0` for the initial spawn state
  (`applied_control: null`, `transition: null`). For every `k >= 1`,
  `sensor.applied_control` is the input applied from frame `k - 1` to `k`.
- **Steering** uses Chase's native sign (`+1` left, `-1` right). Automa flips
  it at `ChaseSimCar`. The unwrapped changes in `atan2(z, x)` reported by
  `yaw_delta_rad` and `yaw_rate_rad_s` are positive for a right turn.
- **Model inputs** use only `config.json["sensor_metadata"]` (FPS and camera
  intrinsics) and `trajectory.jsonl`'s `identity` and `sensor`. Ground-truth
  pose, vehicle parameters, camera extrinsics including height and pitch,
  and transition labels belong to `evaluator_metadata` and `evaluator`.
- **Validity flags** in `config.json["summary"]` include `any_contact_limited`,
  `any_excessive_step_yaw` (inter-capture yaw exceeds
  `validation.maxStepYawRadians`), `zero_displacement`, `low_yaw_excitation`
  and `valid_for_turn_id`.

For [PiCar rendering](docs/camera.md#picar-rendering), set
`"rendering": "picar"` in `capture`. This sets `capture.surface_version` to 2.
Select `picar-v1` for the original surfaces. The export records the effective
light level and material seed under `evaluator_metadata.picar`. Set
`overrides.materials.seed` to vary texture and camera noise. The episode
`seed` is a label. With the optional wide lens, `camera_intrinsics`
reports `projection: "equidistant"`, the effective fields of view and
zero barrel distortion.

The map or `overrides.fidelity` can enable a [delay or raised
floor](docs/fidelity.md). With `fidelity` present, the effective settings and
materials appear in `evaluator_metadata.fidelity`. Each `evaluator.fidelity`
gives lift, pitch, remaining delay and actual speed for that frame. Add
`lift` to nominal camera height and subtract `pitch_up_radians` from nominal
pitch down. The sensor control is the sampled **command**, including during
a delay. After each step the evaluator also reports `actuator`. In the
[RC model](docs/rc.md), it contains the simulated servo position and
mean signed motor duty expressed as direction and throttle magnitude.
With `overrides.fidelity.objectMotion` enabled, `evaluator.object_motion`
records the current positions of profiled objects at each capture. Keep
these fields separate from the sensor inputs.
The evaluator also includes `motor_speed_units_per_second` and records
the RC overrides in its configuration metadata. RC drive, a raised pad
or positive lag sets `summary.variable_speed_model` and excludes the
episode from constant-speed turn identification. Changing appearance
alone leaves the validity criteria unchanged.

### Renderer benchmark

```sh
cmake --build simulator/native/build --target native-sim-bench
simulator/native/build/native-sim-bench --full-only --hash
simulator/native/build/native-sim-bench --map simulator/native/maps/showcase.json --full-only
```

The benchmark reports median and p90 times over the tour, including the
generated stress scene. With no map argument it includes `maps/room-run6.json`
when present. See the [performance report](docs/rendering-performance.md) for
the measurement method and the byte-for-byte tour comparisons. The
[room fit](docs/room-run6-fit.md) describes calibration against run 6 and
the [renderer gaps](docs/room-run6-gaps.md) describe the remaining visual differences.

### Checks

Install the [test dependencies](../../tests/README.md) before running the
Python checks.

```sh
ctest --test-dir simulator/native/build --output-on-failure
python3 tests/run.py --systems commands -k commands.simulators
python3 tests/run.py -k simulators -k RecordedProcessStopTests
python3 -m scripts.validation.check
simulator/native/build/automa-native-sim --benchmark
simulator/native/build/automa-native-sim --render /tmp/native-camera.jpg
```

The Python systems tests use disposable runtime roots and ephemeral ports
to exercise the native binary through the Chase adapter and CLI. They skip
without the built binary. CTest covers motion, scene loading, rendering,
camera output, datasets and the include graph.

`--benchmark` measures 100,000 physics steps and 30 render-plus-JPEG frames.
Measure delivered camera rate and end-to-end decision latency separately.

To regenerate the JavaScript reference, substitute your Metrics UI checkout
path in both arguments.

```sh
node --import /path/to/metrics-ui/node_modules/tsx/dist/loader.mjs \
  simulator/native/tests/generate-reference.mjs /path/to/metrics-ui
```
