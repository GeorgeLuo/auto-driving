# Spatial traversal benchmark

This benchmark runs the SPEC-3 traversal strategy through the production
decision cycle with truth-backed understanding providers by default. It isolates failures
in exploration, collision avoidance, return and stop, exposes gaps in
`SpatialContract`, and provides a reference for replacing one oracle provider
at a time. Proposal and plan read the contract at `memory.seam`, their
strategy publications and state, and the host's control applications.

## Run and inspect

Use the repository Python environment with NumPy and OpenCV, and build the
[native simulator](../../simulator/native/README.md) or point
`AUTOMA_NATIVE_SIM_BIN` at an existing build. The binary defaults to
`simulator/native/build/automa-native-sim`. Runs use fixed starts from the
suite and advance five native frames per decision.

```sh
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --out /tmp/spatial-eval
python3 -B -m scripts.spatial_benchmark run --suite objects --out /tmp/spatial-objects
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --slam keyframe --trial V1 \
  --render-every 50 --out /tmp/spatial-v1
python3 -B tests/run.py --systems spatial_benchmark
```

Each trial writes `trace.jsonl` with decisions, targets, approach failures and
plan verdicts, plus `summary.json` with the grades. The suite summary contains
the same trial grades. Without `--out`, results go to
`runtime/spatial_benchmark/<suite>/<stamp>/`. Rendering adds periodic PNGs and
a final view of the belief map, truth route and frontier bearings in place 0.
The orange boundary cells still depend on a column prior. Black cells are
supported by parallax or confirmed contact. The estimated pose is cyan.

## Oracle assumptions

- Calibration uses the native Ackermann response, including its nonlinear
  signed steering curve. Contacts use swept travel shortfall in the native
  zero-slip model. Clearance calibration uses a fixed quantile of one.
- SLAM knows the exact location of visible cells. Camera rays stop at the first
  occluder. Floor in the blind band is supported for clearance only where a
  contact-free footprint fully covered a grid cell. Those cells do not count
  toward survey coverage until imaged.
  Viewpoint and route estimates use the resulting local knowledge.
- Every suite map, including O1 and O2, has visible perimeter walls marked
  `boundary`. The simulator excludes them from box collisions. Their inner
  faces sit inside the map rectangle, so the footprint clearance around
  observed walls bounds motion before the simulator's collision edge. SLAM
  uses its own grid and leaves thin-hazard flags false because a visible face
  gives no box thickness.
- The native contact model inflates boxes by the body radius on both box-local
  axes. The oracle reserves a conservative corner allowance of √2 times the
  body radius plus half a grid-cell diagonal around a seen obstacle. The
  envelope distinguishes observed limits (`parallax_verified`) from unknown
  limits (`abstain`).
- An unknown near field can request a rotational sweep as an epistemic need.
  The strategy chooses whether to serve it. The filter allows a sweep into
  unknown space at creep speed within the probe allowance and with room from
  known obstacles. A reverse sweep also requires a known centreline.
- SLAM counts a mission's explicit `abandoned` event once, using the mission
  frame, and counts recovery escalations once per episode. Repeated failures
  make a frontier unresolved. Unresolved floor still has to be seen for
  coverage credit. A stalled approach exhausts its progress budget. If the
  escape succeeds, the mission reports abandonment and can name a new target
  during the neutral handoff back to exploration.

## Oracle perception

The production d1 hosts receive a 4 × 3 RGB placeholder through the front
camera feed on every decision. Its capture time is the decision timestamp,
and its metadata names the decision. The providers use the pose at that
paused decision boundary and ignore pixel content. `perception_summary`
carries the boundary evidence to observation, and the tracker publishes its
own typed record after the first pair. Trial summaries record the sum of the
perception step's measured durations as `perception_seconds`.

- The virtual image is 640 × 480 with square pixels, principal point
  (319.5, 239.5), and the map's vertical field of view. The camera sits
  over the body centre at the map's height and pitch with zero roll. The
  division lens uses `p_distorted = p / (1 + k * |p|²)` on focal-normalized
  rays. Its coefficient matches the native barrel warp at the image corner.
  Oracle calibration publishes that coefficient with the same focal length
  and pitch, and gives SLAM the camera height in action-seconds. Feature-tracks
  records carry the virtual image dimensions.
- The boundary oracle defaults to 65 equally spaced bearings across the
  rectified horizontal field. It uses the same conservative 5 cm occluder
  raster and half-cell sampling as the SLAM camera. The floor-level cast
  ignores occluder height and clips at three action-seconds. A ray with no
  hit, including a ray leaving an unmarked map edge, reports the range limit.
  The departure at the base is rounded to the nearest virtual rectified row
  along the bearing, including bases in the camera's blind band. Sigma is
  one central row. Stop log-odds are +8 on a hit and −8 otherwise. Adjacent
  bearings whose ranges differ by at least 0.25 action-seconds both score
  0.95 for a jamb, with 0.05 elsewhere. The prior never abstains.
- For each bearing the perspective field samples the rectified centre row.
  Up is the clockwise angle from image up to projected gravity-up.
  Latitude is positive above the horizon. Previous-tick focal length and
  pitch define the rectified grid and quantization. Cold start uses the
  virtual camera optics and epoch zero. Later priors carry the supplied
  optics epoch.
- Tracks use a seed of 3, 512 uniform floor landmarks and 12 uniform landmarks
  per vertical face up to each box's height. A point must project in front
  of the camera and inside the image on both decisions. Oriented 3D box
  intersections block a point only when a hit precedes the point on its
  sight line. The tracker applies a constant minimum eigenvalue of 1 and
  independent 0.2 px Gaussian noise per coordinate after testing visibility.
  The capture timestamp seeds the noise, so successive pairs share the same
  measurement of their common image. The tracker omits shading and texture
  strength.

## Grades

The spec grade requires at least 95% of the reachable floor to have been
seen, zero open frontiers, zero contacts, and return within 0.34
action-seconds and 0.5 radians of the spawn. The trailing ten decisions must
command zero throttle and have unchanged position and heading on every
native frame. The mission phase does not enter that stop count.
`stuck_reported` and the decision budget are separate checks. The runner
runs to confirmed mission stop, a stuck report, or twice the suite's stall
limit or decision budget. The strict grade (`spec`) uses the prefix ending
at the first original limit, if reached. The slack grade uses the full run
and relaxes coverage to 90%, return distance to 0.68 action-seconds and return
heading to 1.0 radian. Both grades use the same stop and contact criteria.

The drift record compares each decision's published origin fix with the
co-timed native pose before the command is applied. Final and RMS ATE
use a single rigid SE(2) alignment with fixed scale. RPE is RMS translational
error in the local frame over one action-second of distance travelled,
divided by that distance. Shorter runs use their available distance. A
stationary run has no RPE. Drift does not affect either grade.

The legacy grade is available where a map has a room sidecar. It checks room
entry depth (0.4 m), a full survey turn per room, return to the start room
within 0.75 m, ten trailing zero-throttle commands, at most three impacts,
and the trial budget. Impacts count runs of native contact frames. It lets
readers compare with earlier room-based evaluations.

## Refresh the baseline

Run both full suites from the code under review using the output paths shown
above. Regenerate [`baselines/oracle.json`](baselines/oracle.json) from the
suite summaries. Record HEAD as the source commit and flag any local code
changes used for the runs.

```sh
python3 -B - <<'PY'
import json
import subprocess
from pathlib import Path

commit = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
dirty = bool(subprocess.check_output(["git", "status", "--porcelain", "--untracked-files=all"]))
keys = ("passed", "coverage", "contacts", "return_distance_tau",
        "return_heading_rad", "stopped_decisions", "decisions")
baseline = {"commit": commit, "working_tree_changes": dirty, "suites": {}}
for name, directory in (("eval_suite_v1", "spatial-eval"), ("objects", "spatial-objects")):
    summary = json.loads((Path("/tmp") / directory / "summary.json").read_text())
    baseline["suites"][name] = {
        trial["trial"]: {**{key: trial["spec"][key] for key in keys},
                         "termination": trial["termination"]}
        for trial in sorted(summary["trials"], key=lambda trial: trial["trial"])
    }
Path("scripts/spatial_benchmark/baselines/oracle.json").write_text(
    json.dumps(baseline, indent=2) + "\n", encoding="utf-8")
PY
```

## Replace an oracle provider

In [`build_cycle`](run.py), replace the `provider=` argument of a single
memory host such as `ContactMonitor(provider=MyContactProvider(...))`.
Implement its update protocol in
[`providers.py`](../../implementations/decision_cycle/memory/shared/spatial_understanding/providers.py).
The host keeps the returned state and passes the previous state, current
understanding inputs and upstream estimates to the next update. Keep the
other three providers, host order, seam publisher, strategy and grading
constant for the comparison. A replacement SLAM provider receives the oracle
boundary and tracks in `UnderstandingInputs`. It can pass free, occupied and
certified footprint masks with its own estimated pose to
[`MapPipeline`](../../implementations/decision_cycle/memory/shared/spatial_understanding/mapping/pipeline.py).
The pipeline derives the place graph, clearance envelope and sweep needs.
The estimator supplies its own origin fix and can expose a `belief_raster`
for benchmark rendering.

`--slam oracle` is the default. `--slam keyframe` replaces only the SLAM
provider. Keyframe SLAM needs the installed vehicle's footprint radius in
action-seconds. The benchmark uses the map's vehicle settings for this
installation parameter and marks application timestamps as ends of native
motion samples. The provider keeps quantized angles, acquisition optics and local
poses. It computes the local polar envelope from those observations and still
uses the shared raster mapper for the Place graph. Loop recognition and pose-graph
optimization are deferred.

### Proposed clarification to SPEC-3 §4.3.6

A camera observation may support provisional travel over the floor it actually
imaged, within the conservative range of that observation. A clean traversed
footprint or sufficient ground-speed parallax verifies floor. Single-view floor
support stays provisional. When a proposed path crosses it, the envelope sets
`zero_parallax` so Strategy can moderate speed against the calibrated clearance
bound. The provenance describes the limiting boundary. A parallax-verified wall
can therefore end a path that still crosses provisionally supported floor.

The first unsupported part of the swept footprint limits ordinary travel. A
distant return supplies no evidence for a blind band or for space behind an
occluder. Earlier views may supply that evidence when their frusta covered the
patch. When the near field remains unknown, the existing sweep rules apply.

The native V1 comparison replays the same 12 applied controls in the original
hallway and with a 3 cm high obstacle. At decision 13 keyframe SLAM takes control.
Each scene runs to decision 100 under two floor rules, one requiring verified
support and one permitting imaged support. The test checks the physical pose at
handoff, the bounds against simulator walls, sweep use, and contacts. Perception
and calibration use the benchmark oracles.

```sh
python3 -B tests/run.py --systems spatial_benchmark -k NativeFloorEvidenceTests
```

## Measure the SLAM replacement

Use the native simulator and the same trial IDs to repeat the diagnostics.

```sh
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --slam keyframe \
  --diagnostic streaks --trial V1 --trial V2 --trial C1 --out /tmp/spatial-streaks
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --slam oracle \
  --diagnostic replay --trial V1 --trial V2 --trial C1 --out /tmp/spatial-replay
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --slam keyframe \
  --strict --out /tmp/spatial-strict
```

- `streaks.jsonl` records the column labels and exact first box-face ranges
  before each command. The leakage counts are cell-decisions. A floor cell
  counts if it falls beyond a contributing scan's first true wall by more
  than half a cell diagonal and no retained scan saw it unobstructed. Causes
  can overlap across scans. Range/raster error survives replacing the
  acquisition pose with truth. Pose error disappears under that replacement.
  Reprojection isolates movement of a scan after acquisition. The fused
  estimator has no FLAT extension or cap-to-floor painting.
- `replay.jsonl` compares both seams before the oracle's command is applied.
  Both SLAM providers receive the same inputs and previous oracle strategy
  publications. The shadow reads the resulting perception and controls, and
  the trace records the co-timed truth pose for comparison. The oracle alone
  drives. The envelope comparison uses the explore risk quantile. Target
  choice calls the production ranker without a previous target and compares
  viewpoints using the mission's position and heading arrival tolerances.
  Each doorway is sampled along its opening at truth-reachable points. First
  seen and first standable mean any such sample is seen or standable.
- Each diagnostic has a per-trial summary beside its trace. `--strict` ends
  at the original grading window, so drift also uses that window.

## Measure the camera-physics gap

`--slam handicapped` uses the same truth camera, exact pose, footprint
certification and breadcrumbs as the pure oracle. Three independent switches
change the published evidence.

- `range` uses the D1 departure-row sigma and the camera height to publish
  `sigma_angle * (height**2 + range**2) / height` for a wall. Its best imaging
  range is retained in the fixed map. A seen wall still closes a frontier.
- `parallax` gives newly imaged cells provisional support. Verification
  requires the same cell in two translated views whose floor and elevated
  hypotheses separate by at least √2 times the tracker's 0.2 px noise.
  The 3 cm hazard height comes from the native floor-evidence test.
  Every still-provisional cell can use all its earlier views. The model
  assumes dense trackable texture. Contact-free footprints verify covered
  cells and confirmed contacts supply hard limits.
- `registration` requires overlap with a strictly earlier view acquired
  within the origin capture radius. At least three shared wall samples
  must span one pixel of angle and constrain all three SE(2) directions.
  Graph fixes retain the exact pose and carry the age of the last
  registration.

`--handicap` defaults to all three. `--zp-scope ray` uses the existing
whole-bearing interpretation of provisional floor. `--zp-scope braking`
limits that flag to the swept footprint within the filter's maximum
reaction distance. The timeline additionally tests the actual candidate's
braking distance when attributing a speed cap.

Run the two baseline arms and six handicapped arms with the same simulator
binary. Each command grades both windows.

```sh
for suite in eval_suite_v1 objects; do
  for slam in oracle keyframe; do
    python3 -B -m scripts.spatial_benchmark run --suite "$suite" --slam "$slam" \
      --out "/tmp/spatial-gap/$suite/$slam"
  done
  for handicap in range parallax registration range,parallax,registration; do
    python3 -B -m scripts.spatial_benchmark run --suite "$suite" --slam handicapped \
      --handicap "$handicap" --diagnostic evidence --out "/tmp/spatial-gap/$suite/$handicap-ray"
  done
  for handicap in parallax range,parallax,registration; do
    python3 -B -m scripts.spatial_benchmark run --suite "$suite" --slam handicapped \
      --handicap "$handicap" --zp-scope braking --diagnostic evidence \
      --out "/tmp/spatial-gap/$suite/$handicap-braking"
  done
done
```

`--diagnostic evidence` writes a co-timed `timeline.jsonl` with clearance,
provenance, origin fix, grid changes, coverage, frontiers, and control.
The evidence summary includes doorway timing, missed registrations near the
dock, parallax-attributed speed caps, and safety audit counts. The grade
includes contacts per action-second travelled.

`--diagnostic replay --slam handicapped` drives the handicapped oracle and
shadows keyframe SLAM. Use `--diagnostic replay --slam keyframe` for the reverse
comparison on the keyframe trajectory. Each provider has its own retained state
and receives the same applied controls and perception. In those records the
`oracle` fields are the handicapped reference, and `driver` identifies whose
contract controlled the trial.
