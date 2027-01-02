# Player episodes and camera decision forks

Build with the [native simulator prerequisites](../README.md#build-and-run).
From the repository root, pick a [saved drive](lab.md) of at least 120 steps.
Use a different output directory for each tape. Keep train and evaluation
splits grouped by source drive to avoid sharing nearly identical frames.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-trial
trial=simulator/native/build/native-sim-trial
"$trial" export runs/drive.json player --steps 120 --stride 3 --width 160 --height 120
"$trial" fork player comparison --cut 30 --steps 36
"$trial" fork player control --cut 30 --steps 36 --a color --b color
```

This exports 120 action rows with 40 images. Decision 30 uses the frame
after 30 transitions, before applying command 30. It starts the two 36-step
futures. The third command is a repeatability check. Both trajectories
should coincide and their controller times can differ.

## Files and alignment (schemaVersion 1)

`native-sim-trial export TAPE OUT [--first N] [--steps N] [--stride N] [--width W] [--height H] [--quality Q] [--camera-rendering standard|picar|picar-v1]`
writes a chronological episode. It renders front JPEGs from a verified
tape at the requested cadence. A player tape defaults to `standard`.
For [PiCar rendering](camera.md#picar-rendering) set `--camera-rendering picar`. Live episodes and exports record this in the
manifest as `rendering`. An absent field means `standard`. A fork inherits
this selection for both futures. New `picar` episodes specify
`surfaceVersion: 2`. For an earlier `picar` manifest without that field,
fork verifies the original manifest and uses `picar-v1` to reproduce the
cut and continue each branch. Use the matching assets and JPEG codec.

`native-sim-trial fork EPISODE OUT --cut N [--steps N] [--a edge|color] [--b edge|color]` writes a comparison
with two episode directories `a/` and `b/`. Each starts at the absolute cut
step. The first JPEG is identical to the source episode's saved JPEG.
Later frames come from each branch's own simulator. The comparison's
`manifest.json` has `kind: "fork"`, `schemaVersion`, `cut`, `steps`, `common`,
`a`, `b` and `separation` (final, max and rms position gaps in world units).

[Lockstep tapes](lockstep.md) produce `lockstep` episodes. The export
command starts with the recorded camera settings and accepts explicit
overrides. Keep these programmatic runs distinct from player examples.
Check the recorded exposure steps when choosing the sample stride.
Player, lockstep and branch directories use the same files.

- `manifest.json` contains `schemaVersion`, `kind` ("player", "lockstep" or "branch"),
  `first`, `steps`, `stride`, `fps`, `width`, `height`, `quality`, `device`, `renderer`,
  `capture` (optional camera settings, otherwise null),
  `controller` ("player", "lockstep", "edge", "color" or a custom name), `verified` and
  `imageSource` ("rerendered", "recorded" or "feedback").
- `observations.jsonl` has one row per decision. `step` is the zero-based
  absolute index **before** the command. `timeSeconds`, `dtSeconds`, `image`
  (relative `images/000042.jpg` for step 42, null between sampled frames),
  `imageHash` (32-bit FNV-1a of the JPEG, null for no image), `sample`
  (optional live metadata, null between sampled frames),
  `previousCommand` and `previousApplied` (null at spawn) are available
  before acting. `proposal` is null for player and lockstep rows, the source command at
  the cut and the branch's previous command thereafter. `command` is the
  selected action, `applied` the controls used during this transition.
  `reason` and `decisionUs` are null for player and lockstep rows. All controls use
  `{"forward":true,"reverse":false,"steering":0.0,"throttle":1.0}`.
- `evaluator.jsonl` joins on `step` and contains `classification: "non-sensor"`,
  `pose` and `nextPose` (x, z, directionX, directionZ), `contactLimited`,
  `signedDistance`, `yawDelta`, `travelFraction`, `lift`, `pitchUpRadians`,
  `motorSpeed`, `appliedSpeed` and `lagRemainingMs`. Transition results
  and body measurements refer to the just-completed step. Distance and
  lift use Chase world units, speeds use units per simulated second and
  angles are in radians. When [object motion](object-motion.md) is active,
  `objectMotion` on sampled rows gives the scene at the exposure and
  `nextObjectRevision` on every row counts shifts through that command.
  These fields are absent from observations and policy inputs.
- `tape.json` carries all world settings and complete commands from spawn.
  Keep it, evaluator rows and manifests out of the agent input.

### Live recording hook

Set `EpisodeOptions::recorded_jpeg` to a callable returning the saved front
JPEG as `std::vector<unsigned char>` for each selected absolute step. Calls
start at `first` and advance by `stride`, once per image. The bytes must
correspond to the **pre-step** world and match `options.image` dimensions.
Missing samples fail export. No re-render fills gaps in a live recording.

Use `EpisodeOptions::capture` for an optional JSON object with the camera
settings (up to 4 KiB formatted). `EpisodeOptions::sample_metadata` receives
the same sampled index and returns null or a JSON object with any of
`sourceTimeUs`, `availableTimeUs` (nonnegative integer microseconds) and
`playerView` (short string). Omit private information. Only the two time
fields travel with the cut image into both controllers and their action
rows. The selected view stays in the recording and the non-sensor report
under `common.sample`. The report retains camera settings in `sourceCapture`.
The fork uses the saved exposure at its source step. It does not simulate
delivery delays or assert that the player saw that image at that instant.

## Using the data

For source-time imitation learning, pair `image` with `command`. When
training against modeled delivery delay, use only images available by the
command's timestamp, as in the example below. Keep `applied` as a
separate response label. It includes the simulator's actuator response
during that tick, so using it as a feature would leak the outcome. In RC
mode it represents mean signed motor duty and final normalized steering
servo position. Contact can further limit the travel. Throttle is in [0, 1],
steering in [-1, 1]. Positive steering turns left when moving forward.
A minimal standard-library reader follows.

```python
from collections import deque
from pathlib import Path
import json

def training_pairs(episode):
    root = Path(episode)
    pending = deque()
    latest = None
    with (root / "observations.jsonl").open() as stream:
        for row in map(json.loads, stream):
            now = round(row["timeSeconds"] * 1_000_000)
            if row["image"] is not None:
                available = (row["sample"] or {}).get("availableTimeUs", now)
                pending.append((available, root / f"images/{row['step']:06d}.jpg"))
            while pending and pending[0][0] <= now:
                latest = pending.popleft()[1].read_bytes()
            if latest is not None:
                yield latest, row["command"]
```

## What changes at the fork

The reader verifies the complete source tape and reconstructs the selected
rows from spawn. It retains a copy of the entire world **before** the cut,
including private motor, servo and delay state. It also renders the cut once
to check byte parity before using the recorded JPEG. A mismatched renderer,
codec or asset can produce different pixels despite an identical trajectory.
A mismatch at this cut stops the experiment. A match at one pose does not
verify unseen parts of the scene. Each controller gets the
same saved bytes, decoded RGB, timestamp, interval, previous controls and
proposed command at this decision. Each subsequent step uses its own fresh
front JPEG. The controllers run once per physics tick, independent of the
source image stride. Replaying later player commands would expose the
original future, so each branch holds its own previous selection as the
next proposal. The horizon may extend past the original recording.

The built-in diagnostic controllers keep the proposed direction and
throttle. **Edge** favors the lower half-view with less horizontal
green-channel edge energy. **Color** favors the side whose colors are closer
to a patch of floor sampled at bottom center. Each blends its steering
target with 25% of proposed steering. The reason records left and right
costs. These simple probes can be fooled by texture, lighting or objects
in the reference patch. They cannot infer rear clearance or start an idle
vehicle. For a useful motion comparison choose a forward-moving cut.
`movingAtCut` reports whether the preceding step traveled.

Each side's summary includes its first decision, number of contact-limited
steps, planar path length, straight-line displacement from the cut, final
pose and mean and maximum callback times. `decisionUs` measures wall-clock
microseconds in the callback, excluding rendering, JPEG decoding, physics
and writes. Execution is sequential. Timing varies with machine load and
never advances the simulator. `differentImages` counts unequal JPEG pairs
and `differentCommands` counts unequal selected actions. `separation`
compares post-step planar positions at matched simulated times. These
measurements describe this simulated future and make no performance or
safety prediction for a physical vehicle.

To substitute a subsystem, link `sim_lab` and include
[`lab/trial.hpp`](../src/lab/trial.hpp). For example, compare a proposal
pass-through with the color controller using an existing catalog and renderer.

```cpp
using namespace sim::lab;
TrialController hold{"hold", [](const TrialObservation& observation) {
    return TrialDecision{observation.proposal, "keep current proposal"};
}};
auto report = fork_episode("player", "hold-vs-color", 30, 36, assets,
                           renderer, hold, color_controller());
```

Use independent callback state for each branch. A callback starts at the
cut with no earlier private memory. The JPEG and packed RGB8 buffers are
borrowed only during the call. The evidence interface omits the world, map,
pose, evaluator, episode paths and future actions. This is an in-process
API for trusted C++ code and provides no process isolation. Choose a name
of 1–64 ASCII letters, digits, underscores or hyphens. Return a valid command
and a nonempty reason up to 256 bytes, without private metadata.

## Bounds and repeatability

- Export starts at zero by default and includes the remaining tape unless
  `--steps` selects a shorter interval. Choose 1–20,000 steps and a stride of
  1–20,000 (default 1). The first step is always sampled. An episode allows
  4,096 images, up to 1 MiB per JPEG and 256 MiB of JPEGs in total.
- Player exports default to 320×240 and quality 0.8. Width spans 80–640, height
  60–480 and quality 0.4–0.9. Recorded images must be single-scan three-channel
  JPEGs. Preserve the original aspect ratio when comparing runs.
- Fork requires a sampled source step. Use 1–600 decisions (default 30),
  within the [tape limit](replay.md). Branch tapes include the original prefix,
  while their JSONL rows and metrics cover only the branch interval.
- Choose a new directory in an existing parent. The tool stages files beside
  it and renames the directory on success. A nonzero exit indicates failure.
  Manifests and source rows must retain the writer's canonical serialization.
  Preserve the originals when deriving training formats. Keep additional
  timing records in a separate file.
- Use the same build, asset catalog, renderer and floating-point environment.
  Episodes contain the training JPEGs and settings. New renders still need
  the simulator's named assets. Checksums detect accidental corruption and
  provide no authentication. The reader checks the configuration and
  complete tape trace, the canonical rows, and a combined checksum of
  sampled bytes and timings. A recorded callback is responsible for frame
  provenance and alignment. The verifier cannot establish who saw a frame.

## Reproduce the checks

```sh
cmake --build simulator/native/build --target native_sim_trial
ctest --test-dir simulator/native/build -R '^native_sim_trial$' --output-on-failure
```

The [test](../tests/trial.cpp) replays the commanded prefix independently.
It checks both branches against their own re-rendered JPEGs and applied
controls, including a moving RC cut and an ideal-drive cut at the last
player decision. It also changes just the pixels to check that each
diagnostic responds to the camera, and rejects altered timing or JPEGs.
