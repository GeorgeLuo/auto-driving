# RC drive model

Set `fidelity.driveModel` to `"rc"` in the map document or a `configure`
patch. Omission in a new document selects `"ideal"`, the original model.
The two models use the same normalized `Input` and steering convention.

```json
{
  "fidelity": {
    "driveModel": "rc",
    "startupLagMs": 80,
    "rc": {
      "fullSpeed": 2.22,
      "reverseRatio": 0.6,
      "acceleration": 5,
      "brakeDeceleration": 8,
      "coastDeceleration": 0.65,
      "drag": 1.4,
      "deadband": 0.06,
      "reverseDelaySeconds": 0.12,
      "servoRate": 5,
      "servoTimeSeconds": 0.055,
      "lateralAcceleration": 4.5
    }
  }
}
```

All `rc` fields are optional. The example uses their defaults and adds
80 ms of startup lag (default 0). `rc.fullSpeed` is the forward speed at
full drive in map units per simulated second. Use this parameter for
offline fitting. The legacy `vehicle.speedUnitsPerFrame` applies only in
`ideal`. Set `rc.fullSpeed` to zero to disable RC propulsion.

`world.configuration.fidelity.drive_model` selects the model.
`world.configuration.fidelity.rc.full_speed` gives the RC speed setting.
`world.input` retains the request. `world.applied_input()` reports the last
tick's effective motor duty and final normalized servo position. Recover
signed duty as `(int(a.forward) - int(a.reverse)) * a.throttle`. Coasting,
braking and waiting contribute zero drive duty. `world.fidelity_state()`
reports signed `motor_speed` in map units per second at tick end and
`applied_speed` as signed planar travel divided by the tick duration.
For `ideal`, motor speed mirrors applied speed. Both models report zero
drive duty while waiting and scale duty by the powered part of a tick.

Copy a complete `World` to branch a running experiment. A pose alone
omits velocity, steering and ESC state. The observer's
`set_display_motion` method supplies readouts on a display copy only.
Stepping discards those samples and uses the local physical state.

## Tuning

U denotes one map unit and s one simulated second. Use finite JSON numbers.
Unknown keys, `null`, booleans and out-of-range values fail validation, even
in partial patches or while the parameters are dormant in `ideal`.

| Key | Default | Range | Meaning |
| --- | ---: | --- | --- |
| `fullSpeed` | 2.22 | 0 or 0.01–25 | Forward speed at full duty in U/s |
| `reverseRatio` | 0.6 | 0.05–1 | Reverse speed as a fraction of forward speed |
| `acceleration` | 5 | 0.01–100 | Initial forward acceleration at full duty in U/s² |
| `brakeDeceleration` | 8 | 0–100 | Extra braking at full opposing demand in U/s² |
| `coastDeceleration` | 0.65 | 0.01–50 | Constant rolling resistance in U/s² |
| `drag` | 1.4 | 0–20 | Linear speed loss coefficient during coasting and braking in 1/s |
| `deadband` | 0.06 | 0–0.9 | Inclusive neutral threshold for throttle magnitude |
| `reverseDelaySeconds` | 0.12 | 0–5 | Minimum stationary time before engaging the opposite direction in s |
| `servoRate` | 5 | 0.01–100 | Maximum normalized steering travel per s |
| `servoTimeSeconds` | 0.055 | 0–2 | Servo settling time constant in s, zero for slew alone |
| `lateralAcceleration` | 4.5 | 0.01–100 | Lateral acceleration ceiling in U/s² |

The default forward limit matches 0.037 units per frame at 60 Hz. For
an offline fit, first choose `fullSpeed` from steady straight-line travel
on level ground without contacts. Then fit `acceleration` to the launch
curve and the coast parameters to throttle releases. Fit steering on turns
after fixing the longitudinal parameters. Compare on held-out runs and
keep the initial state, commands, step rate and complete configuration.
A single endpoint can hide timing errors, especially at an obstacle.

## Response to a command

- Input magnitude at or below the deadband means neutral. The rest of
  the throttle range maps linearly onto zero to full duty. An electronic
  speed controller (ESC) delivers drive in the requested direction after
  any active delay. It reads the current request every step.
- During drive, let `V` be `fullSpeed`, `a` be `acceleration` and `q`
  be signed duty, scaled by `reverseRatio` in reverse. A linear motor
  torque curve gives `dv/dt = a (q - v/V)`. For a constant command from
  rest, `v(t) = q V (1 - exp(-a t/V))`. The time constant is `V/a`.
  Lowering the throttle in the same direction settles toward the new
  speed. The drive curve includes net losses under power.
- Releasing throttle lets the vehicle coast. While moving, an opposing
  command brakes first. Speed magnitude falls at
  `coastDeceleration + drag * abs(v)`, plus `brakeDeceleration` times
  opposing duty during braking. Integration stops at zero without changing
  sign. To stop and stay stopped, return the command to neutral before
  reverse engages. Holding the opposing command eventually drives in that
  direction. Neutral alone allows a finite stopping distance.
- After a stop the opposite direction must wait out
  `reverseDelaySeconds`. Neutral time at rest counts toward this interval.
  [Startup lag](fidelity.md) then applies to a powered launch from rest.
  Reapplying power while rolling in the same direction resumes drive
  directly. Neutral cancels a pending launch. No past control is enqueued.
- Steering travels toward the target even while stationary. The normalized
  servo rate equals error divided by `servoTimeSeconds`, limited by
  `servoRate`. Steering angle is servo position times
  `vehicle.maxSteeringAngleRadians`. The bicycle curvature
  `tan(angle) / vehicle.wheelbase` is limited so that
  `abs(curvature) * speed²` stays within `lateralAcceleration`. This
  widens fast turns without changing the reported steering position.
  Positive Chase steering turns left in forward motion.

## Integration and diagnostics

The drive uses simulated time, including explicit steps while paused.
Each frame lasts `1 / fps` s. Coasting, braking and powered motion use
the integrated velocity and distance over each interval. A step can span
a stop, both delays and a launch. Steering and surface projection use
midpoint sweeps no longer than 1/240 s, shortened further for high
possible yaw rates. Each sweep follows the [raised surface](fidelity.md)
and checks existing collision footprints. Contact zeros motor speed and
cuts the sweep short. Sustained demand against a wall can show nonzero
duty and zero motion. Reversing away still observes the interlock.

Step metrics sum signed horizontal travel and signed yaw over the sweeps.
Travel fraction uses absolute achieved and attempted lengths so opposing
movements cannot cancel its denominator. A contact flag covers the entire
tick. Applied speed can remain positive during braking, and the motor can
reach rest or reverse within that same tick.

Patches follow the normal configuration revision rules. Tuning and FPS
edits preserve current velocity and servo position. Changes to an active
timer credit elapsed time. Changing models clears the drive state.
Setting `fullSpeed` to zero immediately clears motion and delays while
keeping the servo. A reset, new map or fresh tour starts from rest.
Pausing or rendering alone advances no timers.

Only RC adds the following fields under `native-state.fidelity`. These
are non-sensor diagnostics. The camera payload remains image-only.

| Key | Meaning |
| --- | --- |
| `motorSpeedUnitsPerSecond` | Signed speed along the surface at the end of the step |
| `appliedThrottle` | Mean signed drive duty over the step, before reverse speed scaling |
| `appliedSteering` | Final normalized steering servo position |
| `braking` | Opposing demand braked motion during this step |
| `reverseDelayRemainingSeconds` | Remaining interlock for the direction opposite the prior motion |
| `tractionLimited` | At least one sweep reached the lateral limit |

## Round posts and clearance

### How the car fits

Both models sweep a rounded rectangle against boxes, round supports and
the map perimeter. Set `s = vehicle.radius / 0.26`. The body measures
`0.34s` across the wheels and `0.47s` between bumpers with `0.034s` corner
radii, all in Chase units (U). It turns with the car. A change in steering
alone does not reshape the envelope.

On level ground the top of the rigid envelope is the larger of `0.180s`
and `camera.height + 0.012s` U. Camera height is absolute. The cap above
the lens scales with the car. On the [raised floor](fidelity.md) the
envelope moves with the deck and allows additional space at either end
for pitch. This conservatively applies the full height across the body.
Horizontal and vertical tangency are allowed.

| Opening | Example | Result |
| --- | --- | --- |
| 0.314 U between chair legs | Room 06 scale, radius 0.046 U | About 0.127 U free per side when centered |
| Same legs | Radius 0.26 U | The body is 0.026 U too wide |
| 0.134 U below the bench | Room 06 camera at 0.09 U | About 0.042 U above the cap |
| Same bench | Studio camera at 0.206 U | The camera rig cannot pass |

On Switchyard measure to the **foot** of the post, diameter 0.38 U.
The striped shaft is narrower. At the shipped scale the minimum straight
side offset is 0.359622 U. Head-on it is 0.424478 U. Passing at 0.40 U
leaves 0.040378 U. At 0.34 U a front corner clips the foot at 0.292220 U
longitudinal separation.

### Contacts and recovery

Within an Ideal step or an RC substep the center follows a straight chord
and heading changes proportionally. The sweep bounds the paths of the
rotating vertices. It subdivides intervals that may contain a contact,
earliest first, even when both endpoints are clear. A collision ends travel
at the first obstruction. The next step may separate or follow a tangent.
There is no automatic slide or repositioning. Repeated pressure alone
cannot push the car through a corner.

Release the blocked direction and try the opposite direction, initially
with the steering used on approach. In RC allow time for braking, the
reverse interlock, any launch delay and the servo. If the other end would
swing into a second object, change the steering and try short alternating
movements. The HUD suggests a direction based on recent contact. A genuine
enclosure can leave no valid movement. Use **R** to restart from spawn.
The [RC tests](../tests/rc.cpp) cover transient strikes, small taps,
steering, retreat and enclosures. The [survey tests](../tests/survey.cpp)
compare passable gaps, blocked supports and scan endpoints.

### Scene approximations

Structural parts use the same transforms as the visible asset. Upright
boxes and strips become prisms. Round vertical cylinders and spheres use
their circular footprint over their height. Elliptical feet use two
covering circles. A near-vertical round support uses short overlapping
cylinders, with at most 0.005 U of sideways travel per segment. A
horizontally mounted cylindrical speaker uses a bounding box. Unsupported
rotations or shapes in the structural list are rejected. Soft bags and
the rigid glTF case retain authored box proxies. Fine trim, textiles and
shading detail need not block a wheel.

Spawn, tour starts, configuration changes and movement use the same
geometry. Earlier tapes that touched a post, a box corner, a wall or
furniture can diverge. Keep the original executable and assets for
historical comparisons. The [truth map close-up](lab.md#reading-the-drive)
measures horizontal clearance to solids in the car's current height
range. It has no role in the agent camera or actuation.

## Reproduce the checks

Use a configured [native build](../README.md) from the repository root.
The tests exercise the equations in an empty 100 by 100 map and check
contact separately using a thin, rotated panel.

```sh
build=simulator/native/build
cmake --build "$build" --target native_sim_rc native-sim-tour
ctest --test-dir "$build" -R '^native_sim_rc$' -V
work=$(mktemp -d)
python3 - "$work/map.json" <<'PY'
import json, pathlib, sys
scene = json.loads(pathlib.Path("simulator/native/maps/chaser-depth-obstacles.json").read_text())
scene["fidelity"] = {"driveModel": "rc", "startupLagMs": 80, "raisedFloor": True}
pathlib.Path(sys.argv[1]).write_text(json.dumps(scene))
PY
"$build/native-sim-tour" "$work/map.json" "$work/drive" 96 8 0 320 240
```

The tour drives straight over the platform using default RC tuning.
For a paired control, change only `driveModel` to `ideal` and use another
output directory. JPEGs are sampled after steps 1, 9, 17 and so on.

The [numerical test](../tests/rc.cpp) uses different, explicit settings
to simplify independent calculations. It sets `fullSpeed` to 2,
`acceleration` to 4, `drag` to 1, `coastDeceleration` to 0.5 and
`brakeDeceleration` to 6. After half a second of full forward drive,
motor speed reaches 1.26424 U/s. Releasing throttle then takes 0.63381 U
to stop. Full opposing demand takes 0.17773 s and 0.10902 U to stop.
The reversal check also verifies a 120 ms interlock followed by 50 ms of
startup lag and the first fractional tick of reverse drive.

For a two-second full-lock turn with the test's 1 U/s² lateral limit,
the largest endpoint gap at 1, 20, 30, 60, 90, 120 and 240 Hz relative
to a 1000 Hz run was about 0.000013 U. This compares constant commands
over equal durations. Different sampling times for changing commands
can change the path.

## Limits

The parameters are illustrative simulator settings without real-vehicle
calibration. Motor speed represents longitudinal surface speed with
no wheel spin. The lateral bound approximates loss of turning authority.
It omits body roll, load transfer, combined tire forces, drift and
suspension. A ramp changes planar travel, height and pitch through its
geometry. There is no gravitational rollback. Collision response arrests
motion without bounce or sliding. Contact timing and curved travel use
finite substeps, so extreme tuning and grazing impacts are approximate.
