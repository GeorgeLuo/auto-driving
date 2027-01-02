# Movable objects

In [Chase Lab](lab.md), open **Options → Track → Object motion**.
New desktop drives enable small movements on contact. The headless
simulator keeps items fixed unless you set `fidelity.objectMotion` to
`true` in the scenario or a `configure` patch. This works in both Ideal
and RC, with every camera mode.

Room 06, Studio, Switchyard and Showcase have profiled props. For example,
a loose ball uses 0.09 kg and friction 0.16, a tool case uses 3 kg and
0.62, and an office chair uses 9 kg and 0.09 to approximate casters.
These are illustrative values. To add a loose carton, put a profiled
instance in a clear area of `map.instances`.

```json
{
  "id": "packing-box",
  "asset": "printed-carton",
  "x": 0.8,
  "z": 0,
  "rotationRadians": 0,
  "motion": { "massKg": 0.25, "friction": 0.4 }
}
```

Enable the response with `{"fidelity":{"objectMotion":true}}`. Leave walls,
doors and structural furniture without profiles. Legacy `map.obstacles` and
all unprofiled instances stay anchored. Both profile fields are required
finite numbers. Mass ranges from 0.02 to 50 kg and the dimensionless
effective friction coefficient from 0.05 to 1.5. A scene permits up to
32 profiled instances with 1 to 32 solid pieces each, counting the
slices of inclined supports. Place them clear of
other solids and the raised pad. A prop already embedded in either cannot
move. Profile dimensions come from the shared collision geometry. For a
legacy centered footprint with no upper limit, the visual parts supply
a conservative height bound so ceilings do not pin floor objects.

## Interpreting an impact

The car stops at its usual first contact. Only the first contacted object
can move in a step. Simultaneous contact with distinct objects is treated
conservatively. The closest points on the chassis core and solid determine
the normal. The incident speed includes the turning bumper's motion.
Ideal driving uses distance per active simulated second. RC driving solves
for speed at contact within the powered, coasting or braking substep.

The object slides along that normal and settles within the same step.
Let `v` be the closing speed in map units (U) per second, `m` the mass
in kg, `mu` the friction coefficient and `r` the configured car radius in U.
The estimate shares momentum with a nominal 1 kg car, retains 35% of the
shared speed, then applies constant friction and a smooth distance limit.

```text
u = 0.35 v / (1 + m)
s = u² / (2 × 9.81 × mu)
L = min(0.08 U, 0.35 r)
distance = L s / (L + s)
```

At 2 U/s, radius 0.26 U and friction 0.4, the predicted unobstructed
head-on slide is 0.02665 U for 0.25 kg and 0.00372 U for 3 kg. Keeping
physical speed constant when changing Ideal FPS requires adjusting
`vehicle.speedUnitsPerFrame`. RC speed already uses simulated seconds.

The translation sweeps all parts against the car, the map perimeter
and every vertically overlapping solid, including other movable objects.
The pad's footprint is reserved up to its maximum height. Tangencies,
stationary pressure, closing speeds below 0.03 U/s and slides under
0.000001 U produce no displacement. A moved object remains latched until
the chassis clears it horizontally by 0.09 U. Holding drive or toggling
neutral cannot repeatedly inject momentum.

These are scale assumptions for a reproducible approximation. The
9.81 U/s² acceleration, mass and losses are illustrative. The model
omits angular dynamics, continuous pushing, rolling, stacking, rebounds
and chain reactions. A ball uses the same slide with lower effective
resistance. A fast impact still clips against thin obstacles along its path.

### Cost

In a Release build on x86-64 Linux, stepping straight from Room 06 spawn
under full Ideal drive for 90 ticks moved the backpack once. The median
cost was 2.20 µs per tick with motion on and 1.95 µs with it off. This
measures five batches of eight runs after warmup, each from a copy of
the same initial world. It excludes rendering, recording and observer
updates. A change to the scene also invalidates cached lighting on the
next camera render. See [PiCar costs](rendering-performance.md#picar-rendering).

## State and replay

`World::configuration.document` describes the starting layout.
`configuration.map` is the current immutable scene used for rendering,
sensing and collision. A translation replaces its shared map once and
retains shared assets. Idle ticks and fixed contacts reuse the map.
Compatible settings changes preserve positions. Disabling the response
freezes positions. Reset, map replacement and fresh tours start again at
the authored locations.

`World::object_motion()` exposes a displacement revision and ordered
`objects`, each with the map object index, position and latch. The index
is in `Map::objects` including legacy obstacles. Only actual translations
increment this revision. Releasing a latch leaves it unchanged. Neither
action is a configuration revision. Evaluators can use
`World::object_state()` for the same data as JSON. It belongs outside the
camera and controller inputs.

For an observer, install the corresponding settings, frame and vehicle
pose before `set_display_objects(state)`. Send the full ordered set when
reporting motion, including latches even if the displacement revision
is unchanged. This validates scene membership, counters, bounds and final
clearance. A display update does not establish the path between samples.
Use a complete World copy or replay from spawn for a physical branch.
[Drive verification](replay.md) includes the revision, ordered indices,
coordinates and latches in the per-step checksum. Compare the same
commands with a fixed layout using
`native-sim-replay drive.json --object-motion false`. [Episode forks](trial.md)
restore the full scene from the prefix before advancing either future.

The `native_sim_object_motion` test exercises both drive models, normal
and glancing impacts, contact release, confinement, copies, replay,
observer updates and capture consistency.
