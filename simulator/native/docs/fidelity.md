# Native simulator fidelity controls

Add an optional `fidelity` object beside `spawn`, `vehicle` and `camera` in a
[map document](../maps/chaser-depth-obstacles.json). The same JSON is a
`configure` payload. For example, to drive onto a platform after 200 ms on wood,
use the following patch.

```json
{
  "fidelity": {
    "floorTexture": "wood",
    "raisedFloor": true,
    "startupLagMs": 200
  }
}
```

| Field | Values | Default |
| --- | --- | --- |
| `floorTexture` | Exact string `map`, `plain`, `wood` or `carpet` | `map` |
| `raisedFloor` | Boolean | `false` |
| `objectMotion` | Boolean. Enable [loose props](object-motion.md) on contact | `false` |
| `driveModel` | `ideal` or [`rc`](rc.md) with optional `rc` settings | `ideal` |
| `startupLagMs` | Finite number in [0, 5000], including fractions | `0` |

All fields are optional. Omission in a patch keeps the previous value.
Set a field to its default to turn it off. Unknown fields, wrong types and
`null` are errors, also in patches. The whole change is validated before it
can take effect. Patches merge before the next playing tick or apply
immediately while paused. This includes enabling the platform under a
stationary vehicle. A paused capture consumes no simulation time.

## What changes

**Surface appearance.** `map` keeps the authored material, including
`map.floorMaterial`. `plain` uses `materials.floor` without grain. `wood`
and `carpet` generate staggered floorboards and blue-grey pile in world
coordinates. Both respond to `materials.seed` and
`materials.textureScale`. This selection affects the floor plane only.
Lighting, shadows, camera effects and the materials on objects still apply.
The texture choice has no effect on friction or motion.

**Raised floor.** A dark platform with a yellow perimeter stripe sits
0.75 map units ahead of `spawn`, aligned with its heading. It is 0.80 wide
and long, with a level 0.40 square top 0.06 high. All four edges rise 0.06
over a horizontal run of 0.20. Multiply those dimensions and the placement
distance by `min(1, map.columns / 5, map.rows / 5)`. The platform stays fixed
when the vehicle turns or a tour starts elsewhere. For a custom map, leave
clear space ahead of spawn. Placement ignores nearby obstacles and walls.

The same dimensions define the rendered triangle mesh and the physical
surface. Body lift samples the surface at the vehicle centre. Pitch uses
the height difference half a wheelbase ahead and behind, so the nose
starts rising before the centre reaches the bevel. Camera height increases
by the lift and camera pitch down decreases by body pitch up. Straight
travel uses the distance along each facet, including both bevels on a long
step. On a grade of 0.30, horizontal speed is divided by `sqrt(1 + 0.30²)`
in either direction. The bicycle model uses that horizontal travel for
steering and swept contacts. The [rigid envelope](rc.md#round-posts-and-clearance)
uses lift and pitch throughout the sweep. On a pad the body can clear a
low strip or strike an overhang it would pass below on level ground.

**Drive response.** A positive `startupLagMs` delays engagement when a
powered direction is first sampled from neutral or changes sign. Neutral,
zero throttle and zero vehicle speed stop immediately on that step and
cancel any wait. Steering alone cannot move the vehicle. Holding a powered
direction against an obstacle leaves it engaged. Each step samples only
the latest input. Repeated commands in the same direction preserve progress.
When a wait ends partway through a tick, the current throttle applies for
the remaining fraction.

The timer advances by `1000 / fps` ms per step, including explicit paused
steps. A rate change preserves elapsed simulated time. Editing an active
delay credits the time already spent waiting. Disabling it cancels the
wait. A new delay does not interrupt an already engaged direction. As in
the base simulator, `speedUnitsPerFrame` is a per-step distance, so a change
to `fps` also changes speed per simulated second. A new world, `reset`,
`load-map` or a new tour starts with the drive at rest.

## Observing a run

With `fidelity` present in the active document, the non-sensor
`native-state` query includes a `fidelity` object. The same quantities are
available to local tools through `World::fidelity_state()`.

| JSON key | C++ member | Meaning |
| --- | --- | --- |
| `lift` | `lift` | Body centre height above flat ground in map units |
| `pitchUpRadians` | `pitch_up` | Body pitch in radians, positive nose up |
| `lagRemainingMs` | `lag_remaining_ms` | Simulated milliseconds still to wait |
| `appliedSpeedUnitsPerSecond` | `applied_speed` | Last step's signed horizontal displacement divided by its duration, including lag and contact |

`appliedCommandSequence` still identifies the command sampled by the step,
even while waiting. The camera sensor carries only the rendered image.
Use the readouts as evaluator data.

## Repeat a straight drive

After [configuring a native build](../README.md), run these commands from
the repository root. Point `build` at your configured build directory.

```sh
build=simulator/native/build
cmake --build "$build" --target native-sim-tour native_sim_fidelity
ctest --test-dir "$build" -R '^native_sim_fidelity$' -V
work=$(mktemp -d)
python3 - "$work/map.json" <<'PY'
import json, pathlib, sys
scene = json.loads(pathlib.Path("simulator/native/maps/chaser-depth-obstacles.json").read_text())
scene["fidelity"] = {"floorTexture": "wood", "raisedFloor": True, "startupLagMs": 200}
pathlib.Path(sys.argv[1]).write_text(json.dumps(scene))
PY
"$build/native-sim-tour" "$work/map.json" "$work/drive" 54 1 0 320 240
```

At 60 Hz the first 12 steps with this configuration are stationary.
Step 13 moves 0.037 map units. The tour numbers JPEGs from zero, so
`frame_00012.jpg` shows step 13. For a control, repeat with all defaults
in a separate output directory.

With just `raisedFloor` enabled, the test drives straight from each bundled
spawn at full throttle. The following results use the bundled settings.
Step zero is the spawn pose.

| Map | Steps with positive lift | Peak lift | First contact step |
| --- | --- | ---: | ---: |
| chaser-depth-obstacles | 10–31 | 0.0600 | 66 |
| showcase | 10–31 | 0.0600 | 58 |
| showcase-boxes | 10–31 | 0.0600 | 58 |
| room-run6 | 7–22 | 0.0432 | 26 |
| switchyard | 10–31 | 0.0600 | 95 |
| studio | 10–31 | 0.0600 | 114 |

On the default map at step 12 with no lag, lift is about 0.02701,
pitch up is 0.12970 rad and speed is 2.12637 units/s, compared with
2.22 on level ground. The test also checks rendered height with vertical
rays clipped just above and below the expected surface, seeded RGB changes
and exact explicit-default parity.

These are deterministic simulator experiments. The surface model has no suspension,
roll, slip or gravity-driven coasting. [RC](rc.md) adds motor dynamics. Turning estimates
the slope along the nominal step before recomputing the turn with the
projected distance. Large yaw changes within a single step reduce accuracy.
The parameters have no real-vehicle calibration.
