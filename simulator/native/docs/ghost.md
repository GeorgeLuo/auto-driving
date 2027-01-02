# PiRacer ghost comparison

Run from the native simulator directory with a local, closed recording and
a map whose scale, camera, spawn and layout match the experiment.

```sh
build/native-sim-ghost compare MAP RECORDING OUT [--receipts] [--camera-rendering standard|picar|picar-v1]
build/native-sim-ghost fit MAP TRAIN HELDOUT OUT [--receipts] [--camera-rendering standard|picar|picar-v1]
```

Use `--camera-rendering picar` for [PiCar rendering](camera.md#picar-rendering)
of the simulated images. This leaves the imported frames and motion fit
unchanged. The summary records the selection when enabled.

Each recording is a directory containing a manifest and JPEGs. Fit estimates
RC `fullSpeed` and `acceleration` using only independent pose measurements in
`TRAIN/motion.json`. It then compares both settings on a separate drive from
rest. Without an evaluation `motion.json`, the evaluation explicitly reports
`no-motion-ground-truth`. Controls alone cannot validate motion.

Use a fresh OUT. Open `index.html` for paired images and read `summary.json`
and `frames.jsonl` for the aggregate and per-frame results.

## Preparing recordings

Use completed local copies. Keep camera frames in acquisition order and use
one common clock in integer milliseconds across the experiment. Keep the two
drives disjoint even at their endpoints. Each must have a unique run ID. Do
not split one drive, rename a copied drive or reset timestamps between runs.
A shared JPEG byte sequence across the split also fails the check, even for a
static view. These checks cannot establish independent provenance, detect
all re-encoded copies or correct clock drift. Reserve the evaluation drive
before tuning the map, camera or fitting options.

Two input formats are supported. Both take signed, normalized PiRacer
requests in [-1, 1]. Positive throttle drives forward, negative reverses
and zero releases. Steering +1 is full right. The adapter negates steering
for Chase and splits throttle into direction and magnitude.

### Automa recording

Use a PiRacer recording directory from
[`RecordingWriter`](../../../autonomy/runtime/recording.py). The front
camera must have been recorded as JPEG. The tool reads only the following
parts of that format.

* `manifest.json` has schema `automa_recording_manifest`, `host_name`,
  `run_id` and `entries` set to `manifest.jsonl`.
* Every line of `manifest.jsonl` must be newline terminated, match the
  host and run, have increasing `frame_index`, a unique `frame_id`,
  `status` set to `ok` and null `error`. The JPEG `image_path` must be
  `frames/<frame_id>_front_camera.jpg` or the same with `.jpeg`.
* Frame time uses `timestamp_ms` from front camera capture. A request
  uses `control.steering` and `control.throttle` at `completed_at_ms`,
  the recorded cycle completion time. It must be between capture and
  2000 ms after capture. Requests after the last image are counted but
  never applied. Completion approximates request availability. Delivery
  feedback, application windows and viewer state do not enter this
  default replay. Its `command_source` is `host-requests`. It can replay
  an observe-only run as a hypothetical drive. Such runs are unsuitable
  for calibrating the response to commands sent to a car.

For a recorded PiRacer drive, add `--receipts` to use the signed
`angle`, `throttle` and `sent_at_ms` from the PiRacer adapter in
`control.application.receipt`. This mode requires the
`donkey_http_input` boundary and a successful, applied control on
every Automa row. It rejects missing receipts, observe-only sessions,
Chase receipts and send times outside the cycle completion to host
delivery interval or more than 2000 ms after capture. A send time is
the adapter's software timestamp after the drive call. It cannot prove
motion or account for commands outside the recording, such as watchdog
stops. The flag applies to both Automa drives in a fit. Interchange
inputs always use their explicit timeline. The output identifies these
sources as `piracer-receipts` and `explicit-timeline`, respectively.

This follows the [control convention](../../../autonomy/runtime/control.py)
and the [PiRacer drive mapping](../../../implementations/vehicle/picar/car.py).
Neither input mode measures physical actuation time, a manual override,
network delay or the car's response. No host, plugin or vehicle runs.

### Interchange

For independent camera and command streams, write `manifest.json` with the
following exact fields. No command may precede the first or follow the last
frame. Use `null` only for a known missing image. Keep its timestamp. A
missing file named by a frame is an error.

```json
{
  "schema": "piracer-ghost-v1",
  "run_id": "turn-b",
  "frames": [
    {"timestamp_ms": 1800000010000, "image_path": "frames/a.jpg"},
    {"timestamp_ms": 1800000010097, "image_path": null},
    {"timestamp_ms": 1800000010220, "image_path": "frames/b.jpg"}
  ],
  "commands": [
    {"timestamp_ms": 1800000010021, "steering": 0.2, "throttle": 0.63},
    {"timestamp_ms": 1800000010182, "steering": 0.0, "throttle": 0.0}
  ]
}
```

### Optional evaluator measurements

Supply `motion.json` beside the manifest only for independently measured
vehicle poses. For example, transform an overhead tracker's measurements
into the map coordinate system and align them to the capture timestamps
before import. Anchor the same point on the vehicle as the simulator spawn.
Keep the source identifier short and record the measurement procedure,
clock synchronization, transform, scale and uncertainties with the experiment.
A synthetic reference can test the pipeline, but cannot validate a car.

```json
{
  "run_id": "turn-b",
  "source": "overhead-tracker",
  "poses": [
    {"timestamp_ms": 1800000010000, "x": 0.0, "z": 0.0, "heading_radians": 0.0},
    {"timestamp_ms": 1800000010220, "x": 0.04, "z": 0.0, "heading_radians": 0.01}
  ]
}
```

Coordinates are horizontal map units (U), each in [-1000, 1000]. Heading is
`atan2(direction.z, direction.x)` in [-2π, 2π]. Zero faces +x, positive π/2
faces +z. Each label must match a distinct capture time exactly. Sparse
labels are allowed. The tool never interpolates measurements, starts the
world from a measured pose or corrects drift with subsequent observations.
Omit the whole file if there are no measurements. Missing errors are null.

## Clocks, bounds and replay

The first capture is time zero at the configured spawn, initially at rest.
Ghost selects RC mode even on an ideal map. Map physics, FPS, camera,
materials, startup delay and other [RC settings](rc.md) remain fixed.
Use a whole-number map rate from 1 through 240 Hz.

For capture elapsed time `t` in ms, the paired world has completed
`floor(t * fps / 1000)` steps. A step starting at `k / fps` seconds uses
the latest request at or before that instant, held until superseded.
Before the first request the input is neutral. A request exactly on a
frame boundary can first affect the **next** state. Several captures may
observe one state. Short pulses entirely between step boundaries may
have no effect. There is no extrapolation after the last capture.
For example, at 100 Hz the second frame above sees step 9 and has a
7 ms residual. The first request drives steps 3 through 18 inclusive.

All streams must increase strictly in their own file order. The request
stream must cover the capture window with gaps no greater than 2000 ms,
including the initial neutral interval and final hold. At least one
complete tick must use a request. Other limits per drive are

* 2–2048 frames over at most 120 seconds, 1–10000 commands, at least one
  image and nonnegative integer times through 9007199254740991 ms.
* Unique flat paths under `frames/`, no links, single-scan color JPEGs of
  constant dimensions up to 4096 pixels per side, 8 MiB each, 64 MiB total
  and at most 512 × 2²⁰ source pixels. Comparison fits inside 320 × 240
  preserving aspect ratio to the nearest pixel, without enlargement.
  The result must be at least 80 × 60.
* Manifest up to 4 MiB, entries up to 64 MiB, motion file up to 1 MiB.
  Identifiers must be nonempty, at most 192 bytes, with no ASCII whitespace
  or control characters. Keep filenames simple. Duplicate keys fail.

## Fit and interpretation

Train on a drive with independently measured acceleration and sustained
travel, ideally including clean straight segments. Supply at least four
distinct nonzero simulation ticks with poses and more than 0.01 U of
displacement from the first of these points. A separate evaluation drive
can contain turns, reversals or other challenges. A copy of the same timed
position trace also fails the split check.

The fit minimizes the sum of squared horizontal position errors at the
available post-spawn training captures. It evaluates the supplied baseline
and a 9 × 9 grid, then takes up to 12 bounded Gauss–Newton iterations with
finite differences and backtracking. Both baseline and fit must lie in
the search box, 0.25–6 U/s for `fullSpeed` and 0.25–20 U/s² for
`acceleration`. The tool rejects locally indistinguishable parameters and
reports a result on a bound. The search can still reach a local minimum,
particularly with contacts. The number of candidate evaluations and the
objective sample count are in `summary.json`.

Only training positions enter this objective. Camera pixels, headings and
held-out scores never select the parameters. Every candidate replays the
same requests with `World::step` from the same initial conditions. There is
no time offset search. Delay, wheel slip, model mismatch, clock offset,
scale and errors in initial position can all bias the fit. Check the signs,
registration and trajectories before interpreting a change in scores.
A worse held-out result is possible. Tuning again after inspecting it
requires a new held-out drive.

## Reading the output

Keep results local. Images, poses, commands and run identifiers can be
sensitive. The tool stages the comparison and requires a new destination
under an existing directory.

| Artifact | Contents |
| --- | --- |
| `index.html` and `images/N.jpg` | Offline gallery and aligned panels, camera on the left, baseline next, fitted on the right when available |
| `summary.json` and standard output | Training objective and coverage when fitting, evaluation coverage, RC values, scores, simulated travel and contacts |
| `requests.jsonl` | Imported evaluation requests in PiRacer convention, elapsed milliseconds and zero-based step intervals [start_step, end_step). Empty intervals are unused |
| `frames.jsonl` | Evaluator rows in capture order. Includes elapsed time, completed step count, residual ms, last completed step's request index, observed and simulated poses, paths to panels and errors |
| `before.tape.json`, `after.tape.json` | Reproducible evaluation drives for [native replay](replay.md). The second tape and `fitted-map.json` are produced only by fit |

The per-frame `speed` is signed horizontal U/s over the last completed
simulation step. `motor` is simulated signed mean duty. `servo_right` is
the simulated normalized end-of-step steering, positive right. The travel
length, contacts and actuator diagnostics describe only simulation.

The position RMSE in U uses Euclidean x,z errors. Heading RMSE uses angular
differences wrapped to [-π, π] radians. Both weight each available capture
equally, including repeated observations of one simulated step. Step zero
can diagnose a registration error but has no motion, so aggregate motion
errors exclude it. See `scored_poses`. Missing labels are counted explicitly.
If no post-spawn labels are available, aggregate motion errors are null.
Timing residuals are the age of the simulated state at capture, under one
tick. Long gaps between captures are not filled with generated images.

RGB MAE averages absolute differences in decoded 8-bit RGB channels across
all pixels and available frames. Source images are reduced by averaging
whole pixels in rectangular bins. The software camera renders at the
comparison size, using the map's sensor settings and JPEG quality 0.8.
The output panels are encoded separately at 0.9 after scoring. A lower
image error can reflect lighting, texture, optics or camera pose. It does
not establish improved motion accuracy or performance of a controller.
This is an open-loop correspondence experiment. It cannot predict how a
controller would respond to a different sequence of images.

## Reproducing the synthetic check

With a configured Release build, the following commands create temporary
fixtures and exercise the CLI from the native simulator directory.
The test executable keeps fixtures only if given a fresh third path.

```sh
cmake --build build -j1 --target native_sim_ghost native-sim-ghost native-sim-replay
ctest --test-dir build -R '^native_sim_ghost$' --output-on-failure
work=$(mktemp -d)
build/native_sim_ghost maps/chaser-depth-obstacles.json assets "$work/example"
e="$work/example"
build/native-sim-ghost compare "$e/map.json" "$e/train" "$work/baseline"
build/native-sim-ghost fit "$e/map.json" "$e/train" "$e/heldout" "$work/results"
build/native-sim-replay "$work/results/after.tape.json"
```

The generated examples use 100 Hz, different steering and throttle
profiles, irregular capture times over 4118 ms and a reference RC drive
with 3.17 U/s full speed and 6.42 U/s² acceleration. The held-out input
has the Automa header, committed cycle fields and JPEG layout, with
delivery feedback deliberately different from the requested outputs.
The test also removes labels, perturbs measurements, checks sparse and
missing observations, and rejects copied drives, overlap, invalid times,
unsafe paths and corrupt images. No real vehicle data is included.

### Example results

In one Linux Release run, the baseline used 2.22 U/s and 5 U/s². The
optimizer evaluated 96 candidates for the clean synthetic case. There
were 30 held-out JPEGs, 21 scored poses, eight missing poses and one
step-zero pose. The 411 completed steps replayed successfully.

| Synthetic case | Fitted U/s | Fitted U/s² | Held-out position RMSE (U), baseline → fitted | Heading RMSE (rad) | RGB MAE |
| --- | ---: | ---: | ---: | ---: | ---: |
| Exact | 3.1700 | 6.4200 | 0.57442 → < 1e-12 | 0.06159 → < 1e-12 | 7.012 → 0 |
| Perturbed poses | 3.1701 | 6.4202 | 0.57471 → 0.01465 | 0.06421 → 0.00365 | 7.012 → 0.226 |

The perturbed case adds deterministic sinusoids of amplitude 0.015 U on
each position axis and 0.005 rad to headings in both measurement files.
The blind evaluation kept the same fitted values and image error with
null motion scores. Both drives were generated from the same RC model
used for fitting. These numbers test recovery, timing and separation of
inputs from labels. They give no estimate of real-world accuracy.

Five local CLI runs with a single software rendering worker took a median
of 223 ms for fit including evaluation and 93 ms for compare on the sparse
training recording. These wall times include reading and writing results.
The workloads differ in camera count and size, with six 640 × 360 training
images and thirty 160 × 120 evaluation images. Timing depends on the
machine, scene, sampling rate and storage.
