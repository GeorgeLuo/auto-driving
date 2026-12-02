# Spatial traversal benchmark

This benchmark runs the SPEC-2 traversal strategy through the production
decision cycle with truth-backed understanding providers. It isolates failures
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
python3 -B -m scripts.spatial_benchmark run --suite eval_suite_v1 --trial V1 \
  --render-every 50 --out /tmp/spatial-v1
python3 -B tests/run.py --systems spatial_benchmark
```

Each trial writes `trace.jsonl` with decisions, targets, approach failures and
plan verdicts, plus `summary.json` with the grades. The suite summary contains
the same trial grades. Without `--out`, results go to
`runtime/spatial_benchmark/<suite>/<stamp>/`. Rendering adds periodic PNGs and
a final view of the map, route and frontier bearings. Purple obstacles are
visible only in the debug rendering until the camera observes them.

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

## Grades

The spec grade requires at least 95% of the reachable floor to have been
seen, zero open frontiers, zero contacts, and return within 0.34
action-seconds and 0.5 radians of the spawn. The trailing ten decisions must
command zero throttle and have unchanged position and heading on every
native frame. The mission phase does not enter that stop count.
`stuck_reported` and the decision budget are separate checks. The runner
ends on confirmed mission stop, a stuck report, the suite's stall rule or
the budget.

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
constant for the comparison. For a replacement that consumes features or
priors, capture the camera at the paused decision boundary with the native
`atomic-evaluation-capture` query. Pass its sensor frame in the decision
context and install the perception step that publishes the inputs. The
oracle map rendering uses the oracle SLAM state. The truth trajectory stays
available for grading after any replacement.
