# Drive from camera images in lockstep

`native-sim-lockstep` lets a program drive from camera images alone, with
no server, window or real-time clock. Each process runs one drive from
spawn and waits for every request. When two policies send the same commands,
their observations match even if they take different amounts of time to decide.

## Try it

From the repository root, [build](../README.md#build-and-run) the tool and
run the [Python example](../tools/lockstep.py). It needs Python 3.10 or
newer and no packages.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-lockstep
lockstep=simulator/native/build/native-sim-lockstep
maps=simulator/native/maps
python3 simulator/native/tools/lockstep.py "$lockstep" "$maps/switchyard.json" "$maps/room-run6.json"
```

The example loads every map in three seeded variations and takes one image
of each. It then runs every variation twice for 60 decisions of four steps.
The repeat check compares the images, times, actions and evaluator results.
The short digest in the last column covers just the inputs and actions.
Pass your own map files to check them the same way. An unusable map stops the run
with the reason, before any drive starts. `--delay 2` adds a reaction time
of two steps. Use positive counts for `--seeds` and `--decisions`. The example
checks the timing and step budget before it starts a drive.

The seeds change several things at once. To choose the maps and conditions
yourself, [check them](check.md) first and drive the usable cases with
`--checked checks/report.json`. To run your own policies from the same starts
and keep their drives, [compare them](compare.md).

With the [packaged app](lab.md#research-without-a-source-checkout), use
`"$app" native-sim-lockstep` as the command. For the example, pass both
words as one argument, such as `"'$app' native-sim-lockstep"`.

## Write a policy

```python
import sys
from pathlib import Path

sys.path.insert(0, "simulator/native/tools")
from lockstep import Action, launch


def policy(view):
    """Turn towards the brighter half of the lower third."""
    first = view.height * 2 // 3 * view.width * 3
    row, half = view.width * 3, view.width // 2 * 3
    lower = [view.rgb[i:i + row] for i in range(first, len(view.rgb), row)]
    left, right = sum(sum(r[:half]) for r in lower), sum(sum(r[half:]) for r in lower)
    return Action("forward", steering=(left - right) / (left + right + 1), throttle=0.6)


command = ["simulator/native/build/native-sim-lockstep"]
with launch(command, Path("simulator/native/maps/studio.json"), "--tape", "drive.json") as sim:
    for _ in range(30):
        view = sim.observe()
        sim.act(policy(view), steps=4)
```

`view.rgb` holds `height` rows from the top of the image. Each row has
`width` pixels from left to right with one byte each for R, G and B, and no
padding. With NumPy, use
`numpy.frombuffer(view.rgb, "uint8").reshape(view.height, view.width, 3)`.

## Timing

Every reply after the first carries the same time stamp in three forms.

| Field | Meaning |
| --- | --- |
| `frameIndex` | Completed simulation steps since spawn |
| `simulationTimeSeconds` | Sum of the step durations, as in the [live stream](remote.md#control-from-a-program) |
| `simulationTimeMs` | The same instant to the nearest millisecond |

- An observation is an instant exposure at its stamp. Until an action advances
  time, repeated observations reuse the same image. The first request
  after an idle step also takes a new exposure.
- An action at frame *k* with *n* steps controls the transitions from
  *k* to *k* + *n*. The next observation shows the result at *k* + *n*.
- `stepSeconds` in the first reply is 1 / `fps` of the map. Four steps at
  60 Hz last 66.7 ms.
- Time passes only inside an action. Thinking, observing, refused requests
  and wall-clock delays never advance the drive.

No camera or decision latency is added. To model one, hold the previous
action for the first steps of each decision, as `drive` in the example
does. The [Pi 4 estimates](camera.md#resource-model) give plausible values.
Motor lag and the RC drivetrain belong to the map's
[fidelity settings](fidelity.md) and delay the motion, never the stamps.

## Protocol

Write one JSON object per line to standard input. Read one reply for each.
A reply is a line of JSON. An `observation` is followed directly by
`bytes` bytes of image data. The first line arrives without a request.
Fields can come in any order.

```text
< {"type":"ready","version":1,"format":"rgb8","width":320,"height":240,"stepSeconds":0.016666666666666666}
> {"type":"observe"}
< {"type":"observation","frameIndex":0,"simulationTimeSeconds":0.0,"simulationTimeMs":0,"bytes":230400}
< (230400 bytes)
> {"type":"act","frameIndex":0,"steps":4,"motion":"forward","steering":0.25,"throttle":0.6}
< {"type":"action","frameIndex":4,"simulationTimeSeconds":0.06666666666666667,"simulationTimeMs":67}
> {"type":"close"}
< {"type":"closed","reason":"requested","frameIndex":4,"simulationTimeSeconds":0.06666666666666667,"simulationTimeMs":67}
```

All fields of `act` are required. `motion` is `forward`, `reverse` or
`none`. `steering` runs from −1 (right) to 1 (left) and `throttle` from 0
to 1. `steps` is an integer from 1 to 600. `frameIndex` must name the
current frame, so a repeated or outdated action is refused and never
drives the car twice.

A refused request gets `{"type":"error","code":...,"message":...}` with the
current stamp and changes nothing. `stale_frame` means the action was for
another frame. `invalid_request` covers malformed JSON, unknown or missing
fields, values out of range and lines over 4,096 bytes. Correct the request
and continue.

The drive ends with `close`, or when the input closes between requests. An
action that would exceed `--max-steps` (default 216,000) gets `closed` with
the reason `step_limit` and does not run. These endings exit with status 0.
Status 1 means the map or options were rejected, the input stopped inside a
request or the reader went away. Status 2 means that no map was named.
Diagnostics go to standard error only.

## Options

| Option | Values | Default |
| --- | --- | --- |
| `--patch JSON` | Change to the map. Repeat to combine several | None |
| `--tape FILE` | New file for the evaluator | None |
| `--max-steps N` | 1–216000 | 216000 |
| `--format` | `rgb8` or `jpeg` | `rgb8` |
| `--width`, `--height` | 80–640, 60–480 | 320, 240 |
| `--quality` | 0.4–0.9 | 0.8 |
| `--camera-rendering` | `standard`, `picar` or `picar-v1`. See [PiCar rendering](camera.md#picar-rendering) | `standard` |

The live server sends JPEG images, so a policy sees compressed pixels here
too. `jpeg` delivers the same bytes as a live capture with the same
settings. `rgb8` delivers those bytes decoded. Lens, mounting, light and
seed come from the map.

## Vary a map

A patch replaces only the fields that it names. Each factor can be its own
patch. In `map.obstacles` and `map.instances` it can name [single objects by
ID](maps.md#change-one-thing-and-keep-the-rest), as in
`{"map":{"instances":{"cone":{"x":1}}}}`. Otherwise arrays are replaced as a
whole. The command rejects duplicate keys in a patch and rejects `null` at any
depth.

```sh
dim='{"map":{"light":{"lux":25}}}'
rc='{"fidelity":{"driveModel":"rc","startupLagMs":80}}'
"$lockstep" "$maps/studio.json" --patch "$dim" --patch "$rc" --patch '{"materials":{"seed":8}}'
```

| Factor | Patch |
| --- | --- |
| Texture and PiCar sensor noise | `materials.seed` |
| Light for PiCar exposure | `map.light.lux` |
| Camera mounting and lens | `camera.height`, `camera.pitchDownRadians`, `camera.fisheyeFovDegrees` |
| Starting place | `spawn.x`, `spawn.z`, `spawn.headingRadians` |
| One object | Any field under its `id`, or `{"remove": true}` |
| Floor, motor delay, drivetrain, loose objects | `fidelity` |
| Simulation rate | `fps`. Ideal drive moves a fixed distance per step, so adjust `vehicle.speedUnitsPerFrame` too |

To find out which maps and conditions work before driving, use
[`native-sim-check`](check.md). It loads many maps, combines factors such as
these and shows the first image of each case.

## Evaluate a drive

`--tape` saves the scenario, commands and measured outcome in the
[drive format](replay.md#format-and-reproducibility). The file must not
exist yet. It is written when the process ends, even after a broken
connection. A process killed by a signal may leave no tape. Use a filesystem
that supports hard links. If another drive took the same filename in the
meantime, the save fails and the other result stays intact. Check the exit
status before reading the tape.

```sh
build=simulator/native/build
"$build/native-sim-replay" drive.json                          # verify, path, contacts
"$build/native-sim-trial" export drive.json episode --stride 4 # images with evaluator rows
"$build/chase-lab" --replay drive.json                         # watch it
```

The tape records the world, controls and a `lockstep` camera record. Its
`frames` array lists the distinct steps at which the simulator rendered an
observation, including a requested final image. It does not prove delivery
or store the image bytes. The command-line exporter defaults to the saved
resolution, JPEG quality and rendering mode. Use the same build and assets.
A lockstep export sets both `kind` and `controller` to `"lockstep"`, keeping
automated examples separate from player recordings.

Choose a stride equal to the decision interval for regular observations
from spawn. The exporter samples on the requested grid, including steps
where an irregular policy might have skipped the camera. Cross-check
`lockstep.frames` before treating a new rendering as a policy input.
There is no episode row for a terminal image without a following action.
Use `"$build/chase-lab" --inspect episode` to examine the exported images
and actions. `--replay` starts at the desktop's selected angle. Press **1**
for the front camera. It re-renders at the tape's resolution, rendering
mode and JPEG quality. **Exposure step** marks a frame in the exposure
list. Other frames say **Replay preview**, including the alternate world.
Playback can skip intermediate frames. Use **P** and **.** to step through
them. Press **G** to switch to desktop settings and back. Passing
`--camera-rendering` explicitly starts with the desktop settings.
Keep tapes and exports away from the policy.

## Keep the policy separate

The stream holds images, their size and format, and simulated time. Map,
scenario name, calibration, pose, speed and contact never appear in it, and
no request can ask for them. If your policy may know the lens, pass it the
calibration yourself.

A function called from the example shares a process with the code that
chose the map. To separate the inputs, run the policy on its own and
connect only the two pipes. This does not restrict access to files or
isolate untrusted code. `policy.py` creates
`Lockstep(sys.stdout.buffer, sys.stdin.buffer)` and uses `observe` and `act`
as above.

```sh
mkfifo requests
"$lockstep" "$maps/studio.json" --tape drive.json < requests | python3 policy.py > requests
```

## Repeatability and cost

The same build, assets, options and requests give the same output bytes for
any number of render threads. Nothing is shared between processes, and the
stream contains no wall-clock time. Set `AUTOMA_NATIVE_RENDER_WORKERS=1`
when several drives run at once.

In an initial Linux test on one x86-64 core, the process was ready in about
14 ms with a bundled map.
Four steps and both pipe transfers took about 0.3 ms. Rendering dominates.
In Studio, the median observation took about 13 ms at 160×120 and 167 ms at
640×480, or 54 ms and 509 ms with PiCar rendering. Results are specific to
the simulator and make no prediction for a physical car.
