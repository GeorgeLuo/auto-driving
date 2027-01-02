# Verify and compare a lab drive

Use a saved drive to ask how the simulator responds to the **same commands
at the same simulated times**. The replay tool runs locally without a display,
renderer, controller or server. Keep the run and the report on the evaluator
side. Both contain privileged state and must stay out of driver inputs.

## Run from the repository root

Build with the [native simulator prerequisites](../README.md#build-and-run).
Save a run in the lab, then substitute its filename for `runs/drive.json`.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-replay
replay=simulator/native/build/native-sim-replay
run=runs/drive.json
"$replay" "$run"
"$replay" "$run" --startup-lag-ms 100
"$replay" "$run" --raised-floor true
"$replay" "$run" --floor-texture wood
"$replay" "$run" --drive-model rc
"$replay" "$run" --object-motion false
```

The first invocation verifies the drive. Each subsequent invocation also
runs a second world from the same spawn. Try **one change at a time** to
measure its effect. The flags set absolute values for that second world.
Omitted options retain the recorded settings.

| Flag | Accepted values | Default if absent from the recording |
| --- | --- | --- |
| `--startup-lag-ms` | 0 through 5000 simulated milliseconds, including fractional values | 0 |
| `--raised-floor` | `true` or `false` | `false` |
| `--object-motion` | `true` or `false` for [profiled props](object-motion.md) | `false` |
| `--drive-model` | `ideal` or [`rc`](rc.md) | `ideal` |
| `--floor-texture` | `map`, `plain`, `wood` or `carpet` | `map` |

The command writes a JSON report to stdout. Exit **0** means the baseline
verified. Exit **1** means it differed from the saved `expected` evaluator.
The report then omits the counterfactual. Exit **2** indicates a usage, file,
configuration or asset error, with a diagnostic on stderr.

## Read the report

`baseline` and, when requested, `counterfactual` give the effective fidelity
settings, displacement and evaluator measurements. The scenario, materials
seed, fps, step count and control sequence stay fixed. No extra steps are
added to compensate for a delayed start.

| Field | Interpretation |
| --- | --- |
| `simulationTimeSeconds` | Accumulated simulation time including idle and contact, nominally steps / fps |
| `contactLimitedSteps` | Number of transitions limited by swept contact. Holding against one wall can count many times. The desktop counts the start of each contact instead. |
| `pathLength` | Sum of planar step lengths in Chase world units, including reverse travel |
| `displacement` | Straight-line distance from spawn to the final position in world units |
| `finalPose` | Planar x, z and unit heading vector directionX, directionZ |
| `peakLift`, `peakAbsPitchRadians` | Maximum lift in world units and maximum absolute pitch in radians relative to level, sampled after each step |
| `objectMotion` | When tracking loose items, the final displacement revision and ordered positions and latches for that world |
| `separation` | Final, maximum and root mean square Euclidean distance between the two planar positions at corresponding post-step frames, in world units |

For example, the [116-step test drive](../tests/tape.cpp) on the default
map at 60 Hz starts with 100 straight forward steps. A 100 ms startup lag
costs six steps at 0.037 units each, giving a peak gap of 0.222 units.
Enabling the raised floor alone produces a smaller temporary gap of about
0.018 units. Both vehicles then reach the same obstacle and their final gap
is zero. An endpoint check alone would miss that difference.

Texture alone leaves motion unchanged. This open-loop comparison cannot
measure changes in camera pixels, perception, closed-loop decisions or
real-world accuracy. A spawn-only tape has zero distance and duration.
The desktop opens it as a completed replay at spawn. For reproducible
contacts, use the same assets and physics revision that saved the tape.
A change in [clearance](rc.md#round-posts-and-clearance) can alter the
first impact, subsequent travel and the recorded evaluator result.

## Render camera samples from a drive

Use the [offline dataset tool](../README.md#offline-trajectory-datasets-native-sim-dataset)
to compare the front camera at corresponding steps. For a short verified
drive, convert its input runs to a dataset episode. This example accepts up
to 1,000 runs of at most 20,000 frames each and 200,000 frames in total.
The dataset requires zero throttle for idle commands, which have no
propulsion in either format.

```sh
build=simulator/native/build
cmake --build "$build" --target native-sim-dataset native-sim-replay
work=$(mktemp -d)
"$build/native-sim-replay" "$run" > "$work/report.json" &&
python3 - "$run" "$work/episode.json" <<'PY'
import json
import pathlib
import sys

drive = json.loads(pathlib.Path(sys.argv[1]).read_text())
segments = [
    dict(frames=n, motion={-1: "reverse", 0: "none", 1: "forward"}[direction],
         steering=turn, throttle=power if direction else 0)
    for n, direction, turn, power in drive["runs"]
]
scene = drive["configuration"]
episode = dict(episodeId="drive", map=scene, seed=scene["materials"]["seed"],
               segments=segments, capture=dict(width=320, height=240, stride=6))
pathlib.Path(sys.argv[2]).write_text(json.dumps(episode))
PY
"$build/native-sim-dataset" "$work/episode.json" "$work/frames"
```

Add `"overrides": {"fidelity": {"floorTexture": "carpet"}}` at the top
level of the episode and render into a different directory. With only
the texture changed, compare JPEGs with the same index. The poses
should agree. Keep `evaluator` and `evaluator_metadata` out of training
inputs, including the diagnostics for a delayed start or tilted camera.

## Record from C++

Use [`sim::lab::Tape`](../src/lab/tape.hpp) with a fresh `World` at its
configured spawn. Set the command **before** stepping and append **after**
stepping. Record idle and blocked steps too.

```cpp
sim::lab::Tape tape(world.configuration.document);
for (auto input : commands) {
    world.input = input;
    world.step();
    tape.append(world);
}
tape.save("drive.json");
auto saved = sim::lab::Tape::load("drive.json");
auto report = sim::lab::replay(saved, world.assets, {{"startupLagMs", 100}});
```

`input_at(0)` drives spawn to frame 1. `input_at(size() - 1)` drives the last
transition of a nonempty tape. Replay sets `world.input` to each **command**,
including ones where lag or collision changed the applied motion. Start a
fresh world and tape when changing configuration or resetting. Tour starts,
mid-drive edits, pauses in wall time and input changes between steps are
outside the format. Use an existing parent directory and a distinct filename
for each run. By default, saving stages a complete file beside the destination
and renames it into place, replacing any existing file. The lockstep command
uses `Tape::Write::create_new` to avoid replacing another run. Errors throw
exceptions.

## Format and reproducibility

Version 1 is compact JSON with five required fields. Drives from
[the lockstep command](lockstep.md) have an extra `lockstep` record with
width, height, quality, rendering, format and the strictly increasing
`frames` array of exposure steps. Detailed PiCar also sets
`surfaceVersion` to 2. A checksum detects accidental changes to this
record, independently of motion replay. Earlier readers reject this
extra field. Existing drives without it keep their previous format.

- `schemaVersion` is the integer 1.
- `configuration` embeds the original world document, including spawn,
  map, `materials.seed` and any `fidelity` settings. No source filename,
  timestamps, epochs, frames of imagery or asset files are added. Scenario
  and object identifiers are preserved verbatim.
- `steps` is the total number of transitions, at most 216,000 (one hour at 60 Hz).
- `runs` stores consecutive identical commands as
  `[count, direction, steering, throttle]`. Counts are positive integers
  summing to `steps`. Direction is -1, 0 or 1 for reverse, idle or forward.
  Steering spans [-1, 1] and throttle [0, 1]. For example,
  `[[3,0,0,1],[60,1,-0.25,0.5]]` starts with three idle steps, then
  sixty forward steps at half throttle.
- `evaluator` holds the recorded non-sensor results, including `trace32`.
  This 32-bit FNV-1a checksum covers the compact configuration, commands
  and per-step outcomes including pose, contact and fidelity state.
  With movable props the checksum includes each position and latch and
  the displacement revision. RC also includes the final motor speed, effective duty and servo position.
  It can catch changes hidden by matching endpoints. Collisions are
  possible and it provides no authentication.

The reader limits files to 16 MiB, compact configuration to 1 MiB, JSON
depth to 32 and parser events to 1,612,000. It rejects duplicate keys,
unknown tape fields, malformed commands, invalid counts and missing results.
`Tape::load` checks the envelope. Constructing the replay worlds validates
the full configuration, spawn and named assets against the local catalog.
`verified` requires exact equality of the measured and recorded evaluator
results. For repeatable checks use the same build, floating-point environment
and asset catalog. Changes to arithmetic can fail verification. Asset changes
that leave all measured quantities unchanged can pass it.

Run the focused checks with the configured build.

```sh
cmake --build simulator/native/build --target native_sim_tape
ctest --test-dir simulator/native/build -R '^native_sim_tape$' --output-on-failure
```
