# Chase Lab

Choose **Free drive**, press Enter and steer with WASD. Try **Survey sprint**
to map free floor in 45 simulated seconds. Both use the native Chase vehicle,
collision model, scenes and software renderer. The menu, observer cameras
and HUD run locally. A normal drive opens no network listener. Click the
pen in the upper right or press F2 to hold the view, annotate it and
[export and verify the report](feedback.md).

Choose **Edit a map**, or drop a map file on the menu, to [change a
room](maps.md#edit-on-the-desktop), its objects, the start and the car on a
plan. Press R there to drive it.

## Install and launch

Use the [macOS app or build instructions](../README.md#chase-lab-desktop).
The macOS workflow distributes the whole app, including its libraries,
maps, assets and notices. Use the artifact that matches your Mac. You can
copy the app outside the source tree and open it in Finder. A build on a
different Mac can target that Mac's architecture. The app has no signing
identity or notarization.

For a Linux build with the [native dependencies](../README.md#build-and-run)
plus SDL 2.0.18+ and zlib 1.2.9+, run the following from the repository root.

```sh
build=simulator/native/build
cmake -S simulator/native -B "$build" -DCMAKE_BUILD_TYPE=Release -DNATIVE_SIM_LAB=ON
cmake --build "$build" --target chase-lab native-sim-replay --parallel 2
app="$build/chase-lab"
"$app"
```

Move the Linux binary with its sibling `Resources` directory. Linux uses
the system SDL2, zlib and JPEG libraries. For command-line examples on macOS,
set `app="simulator/native/build/Chase Lab.app/Contents/MacOS/Chase Lab"`
or point it into the relocated app. To check the resources and presenter
without a window, run `"$app" --smoke-test`. This renders the menu and
driving sequence to an SDL software surface using the event queue. It
does not test the window server or graphics acceleration. On macOS it
also checks that SDL is linked statically and any loaded JPEG library
comes from the app's Frameworks directory. A successful run reports
completion after the rendering threads and SDL shut down.

## Research without a source checkout

The same executable runs the server and seven offline tools. Each takes
the same arguments as its standalone counterpart. The app supplies maps
and assets relative to its own location. User paths, including any
`--config` override, are relative to the current working directory. The
commands run without opening a window. Automa itself is a separate client.

In a terminal beside **Chase Lab.app**, set the executable path as follows.
On Linux, use the value of `app` from the build instructions above.

```sh
app="Chase Lab.app/Contents/MacOS/Chase Lab"
```

Try a short experiment in a fresh directory. Passing `--runs-dir` with
`--smoke-test` saves the 30-step scripted drive, a
[feedback example](feedback.md#reproduce-an-example) and a small map from the
editor in `maps/room.json`. The next three commands
measure the effect of removing motor lag, export ten front images and
branch from the same moving decision. The last command opens the two
futures in the [inspector](inspect.md). Press Space to play them.

```sh
demo=$(mktemp -d)
"$app" --smoke-test --runs-dir "$demo"
"$app" native-sim-replay "$demo"/drive-*.json --startup-lag-ms 0
"$app" native-sim-trial export "$demo"/drive-*.json "$demo/episode" --steps 30 --stride 3 --width 160 --height 120
"$app" native-sim-trial fork "$demo/episode" "$demo/fork" --cut 18 --steps 12
"$app" --inspect "$demo/fork"
```

For player data, replace the scripted tape with one saved using K or use
an [episode](trial.md) directly with `fork`. Pick a cut with a recorded
exposure. A [ghost comparison](ghost.md) uses an explicit map and an
independent recording. Run `"$app" native-sim-ghost --help` for its syntax.
A program can [write a map](maps.md) starting from
`"$app" native-sim-map new NAME` and [drive from camera images](lockstep.md)
with `"$app" native-sim-lockstep map.json`. To see which maps work and what the
front camera sees first, [check them](check.md) with
`"$app" native-sim-check maps/*.json --output checks`. A [policy
comparison](compare.md) keeps its drives, and `"$app" native-sim-compare DIR`
measures and verifies them. `"$app" --inspect DIR` opens [both camera
views](testbench.md) at the first different command.
For a [remote session](remote.md), `"$app" automa-native-sim --port 5064`
starts a headless host on loopback. Run `"$app" --connect 5064` in another
terminal to observe it. Stop the host with Ctrl+C.

## Controls

Open the three-line **Controls** icon beside the pen, or use F1 or / for
actions in the current view. Hover over an icon for a hint. Click a
bright row to run it. Dim rows identify keyboard or drag
gestures. Escape or an outside click dismisses the menu. Opening Controls
leaves the clock running. Pause first if you need time to look around.

At home use A/D or left/right to change course. Click a menu row or use
W/S or up/down, then Enter. In **Options** click **Track** or **Car + video**, or switch panels with Tab. Use the
chevrons, A/D or left/right to adjust the selection. Type up to three digits
on **Seed**. Done or Esc returns to the menu. Esc at the menu quits.

| In a drive | Action |
| --- | --- |
| F2 | Annotate the displayed frame. Ctrl/Cmd+S exports a report. Esc leaves feedback. |
| W / S, A / D or arrows | Forward / reverse and left / right. At 60 Hz, steering takes 12 ticks to go from centre to full lock and 8 ticks to return. |
| Shift, Space | Hold Shift for 32% throttle. Space centres the steering and sends neutral (stop in Ideal, coast in RC). During replay Space pauses or resumes. |
| P, period | Pause or play. While paused, hold the desired controls and press period to step one tick. Losing focus pauses a local run and clears keys. |
| 1, 2, 3, 4 | Front camera, follow, north-up overhead, rear. C, Tab or a click on the image cycles views. |
| M, Z | M or a click on the map switches the known floor and ground truth. Z cycles the fixed overview and a 2× view centred on the car. Ground truth adds a close-up scaled to the car. |
| I | Toggle **Details** in a drive, replay or watch. |
| G | Switch between Standard and the last selected [PiCar](camera.md#picar-rendering) version. Other views do not change. Finish a recording first. On a lockstep replay G switches the taped and desktop front camera settings. |
| T | Toggle the four-second **Motion trace** with telemetry in a drive or replay. Clicking the speed readout also toggles it. |
| R, L | Restart the current mode from spawn, or replay the drive from the beginning. |
| F | Finish an active player episode. |
| K | Save the recorded commands through this step. At the menu K saves the last run. |
| Esc | Return to the menu with the run available for replay. Save before starting another drive or quitting. |

Choose from six courses starting with [Switchyard](../maps/switchyard.json).
The desktop uses each map's filename stem as its scenario ID to distinguish
the two showcase variants. The desktop seed (initially 7) sets
`materials.seed`. It changes procedural patterns that use that seed. It
does not randomize the layout. **Floor** changes appearance. **Raised pad**
adds a traversable platform. **Start lag** delays motor engagement. See
[model details, units and limits](fidelity.md).

## Reading the drive

The timer and **Step** follow simulation time. Local drives advance in
fixed steps with at most eight catch-up ticks per display update. A long
stall slows the run without dropping commands. Camera exposures and
display refreshes have separate clocks.

- **Follow** shows the RC car and its steering. The camera moves closer
  near walls and lowers itself under overhangs. The spectator angles
  can crop to fill the window. **View size** sets their render resolution.
  **Front** fits the whole camera image and keeps the instruments outside
  it. **Camera RGB** shows the local front image before JPEG encoding.
  In PiCar mode, **Camera JPEG** shows the decoded front JPEG instead.
  **Local RGB** or **Local JPEG** means the viewer rendered its own
  image from a remote pose. Here **G** affects only the viewer.
  Use the agent camera interface for measurements of delivered pixels.
- During [lockstep playback](lockstep.md#evaluate-a-drive) the front view
  defaults to the tape's camera settings, including JPEG compression.
  **Exposure step** identifies a re-render at a recorded observation step.
  **Replay preview** marks intervening images, the alternate world or an
  override. Press **G** to switch to the desktop camera or back.
- **Details** identifies the displayed camera. **Image** gives the step
  used to render it. **Held** means the pose and relevant view inputs
  stayed unchanged. **Prior** means a newer image is pending. During
  a camera, map or replay change **Previous** identifies the last complete
  picture until the new one arrives. The other readouts follow the live
  state. [Feedback](feedback.md) records both identities.
- The preview keeps one active render and one replaceable request. A
  source change can cancel an obsolete preview. Moving the car does not
  interrupt the active render. The display can skip intermediate poses
  when rendering falls behind. A held preview never becomes a new camera
  observation for a controller or player recording.
- **Known floor** uses a [virtual range scan](survey.md) with exact pose.
  Dark means unknown, grey is observed free floor, white marks returns
  and green traces the recent path. This is a privileged diagnostic,
  independent of camera perception. The gold **Truth** layer shows the
  perimeter, raised pad and collision shapes. Brighter solids intersect
  the vehicle's height range. Changing layers leaves the scan and score
  unchanged.
- To check a pass, pause, select overhead with **3**, switch to **Truth**
  with **M** and press **Z** until **Gap** appears. The close-up keeps
  the car the same size on screen. Its magnification is about 8× for the
  reference car and 45× for the small car in Room 06. The white silhouette
  follows the [rounded chassis](rc.md#round-posts-and-clearance). **Gap**
  measures the shortest horizontal distance to a blocking solid or map
  edge. A tangent can read 0.000 while moving. Red contact cues indicate
  a limited step and suggest which side to check. A cue can persist for
  half a simulated second at rest and clears on free movement. In RC,
  allow the reverse delay to expire before judging the result.
- **U** means a Chase world unit (roughly a metre). Speed in U/s is the
  last step's signed horizontal travel per simulated second. The gauge
  shows the steering angle and drive direction. In Details, compare the
  requested input with what the vehicle applied. The request can change
  while paused. The remote observer only knows the applied input. The
  trace plots command in grey and travel in green as fractions of full
  scale. Red bands mark contact-limited steps. Positive steering turns
  left. Lift is in U, pitch in degrees and delay in simulated milliseconds.
- **Survey sprint** starts on the first directional input or P. The score
  adds one point per observed free square U and subtracts two
  per new contact, with a minimum of zero. Holding against a wall counts
  once. A later hit can replace a free cell. Use the same course and settings
  when comparing scores. This is a game score based on sampled cells.

## Repeat a run and compare one change

1. Start with a known save directory, for example `"$app" --runs-dir runs`.
   Otherwise K writes `drive-<number>.json` in the `runs` subdirectory of
   SDL's per-user Automa / Chase Lab preferences directory. On macOS the
   parent is normally `~/Library/Application Support/Automa/Chase Lab`.
   A terminal launch prints the complete path when saving.
2. In Options choose Switchyard, seed 7, wood, raised pad and 200 ms lag.
   Start Free drive. Pause with P, hold W and advance with period. At 60 Hz
   the first 12 powered steps are stationary. Step 13 moves. By powered step
   30 the car is on the pad. Press T to inspect the response and K to save.
3. Return to Options, set just lag to 0 and choose Replay. **A** uses the
   recording. **B** applies the current drivetrain, floor, pad, object motion and lag to
   the same map, lighting, seed and step-by-step commands. B exists only when these settings differ.
   Press B to swap worlds. The Truth map shows the other path in white. The
   display reports current and peak planar separation, then the root mean
   square gap at the finish. Verification compares A with the recorded
   evaluator. Discard comparisons if A differs.
4. Drop a saved JSON drive on the main menu or pass `--replay FILE`. K in
   replay saves the original. Vehicle keys have no effect on playback.
   Use [native-sim-replay](replay.md) for verification and machine-readable
   comparisons without the desktop. Keep tapes and reports out of model inputs.

A local drive stops at 216,000 steps (one hour at 60 Hz). Reproduction
assumes the same build, arithmetic and assets. These are open-loop input
comparisons. A changed texture can alter camera pixels without changing
the trajectory.

## Watch an autonomous run

Launch the desktop as the native loopback server on a free port.

```sh
"$app" --listen 5064
```

Use `--config FILE` with `--listen` for a custom map. Without it, this mode
uses the regular server's depth-obstacle scene. In another terminal, use
the [existing host workflow](../README.md#build-and-run) with
`sim_url=http://127.0.0.1:5064/` and a fresh host name. Skip simulator
creation and deletion because the desktop owns this server. Stop the
host before closing the app. Esc closes the watcher and its server.

Only WebSocket commands drive or change the simulation. The desktop reads
world copies. It accepts view and map controls, ignores local vehicle keys,
and never pauses the server on focus loss. **Command** is the last
applied command sequence. Click the speed readout or press I for telemetry.
Contacts report the latest sampled step.
Coverage and trails sample the states the window actually observes, so
skipped frames can change them. A new simulation epoch clears the survey.
The HUD, exact pose and extra views stay out of the camera feed. Use the
standard headless server for unattended timing runs to avoid display work.

## Track, vehicle and sensors

In Options, click the tabs or press Tab to switch between **Track** and
**Car + video**. The six courses include [Studio](studio.md), a furnished
room with a window, colored lights and a mix of soft and sharp shadows.
**Object motion** on the Track tab starts on for new desktop drives.
In Room 06, drive straight into the backpack, reverse and look at its new
position. **I** shows **Item shifts** under **Ground truth**. Save with
**K**, disable Object motion and replay to compare with the bag held in
place. The [motion model](object-motion.md) applies only to profiled
objects. Server and offline scenarios keep objects fixed by default.

Use **Scene** lighting for the authored map. **Dim** sets 20 lux, which
shows in PiCar rendering. **Fast** removes local lamps
and directional shadows when creating the scene. It leaves the obstacles
in place. View size changes the follow, overhead and rear display only.
The RC camera size sets the front resolution and episode JPEG dimensions.
Wide frames are letterboxed. JPEG quality affects the PiCar preview and
saved JPEGs. The standard preview stays uncompressed.

**Rendering** selects the look of the front camera. **PiCar** approximates
an indoor camera and draws finer surfaces, light and object details.
**PiCar v1** keeps the earlier, usually faster surfaces and lighting with
the same sensor processing.
**Lens** keeps the map's calibration or uses a 119° horizontal field. The
lens and Dim lighting travel with a saved drive. You can replay a drive in
any rendering. See [PiCar rendering](camera.md#picar-rendering).

**Ideal** uses the original per-frame speed. [RC car](rc.md) adds motor
torque, drag, servo and traction constraints. Releasing the controls in
RC lets the vehicle coast. Pressing Space sends neutral with centered
steering. To brake, request the opposite direction. Release before the
reverse interlock expires to avoid backing up. The front wheels in the
gauge show the servo response. Use I to see its requested and applied
values side by side.

Choose a [camera mode and modeled device](camera.md). The preview panel
shows the scheduled rate and estimated latency. The simulator applies
those delays to the front view. An observer angle, the known-floor survey,
and the true map are independent of this camera pipeline. Use the front
camera interface without HUD, observer or evaluator data to evaluate agents.
See [remote viewing and agent control](remote.md) for separate processes.

## Record a player episode

1. Set **Record run** to **On** in **Car + video**. Select a camera
   rendering, resolution, device, rate and JPEG quality. Start a free drive
   or sprint. The rendering stays fixed until the recording ends.
2. Drive normally. **Rec** confirms capture. **Rec sync** means the
   camera worker is catching up. The simulated clock waits to
   keep exposures on their sampling grid. Lower the sample rate or resolution
   for a smoother drive. Use P and period to inspect individual ticks.
   The paused prompt counts queued steps (up to 128). Each stores its keys and
   view. K and F apply after the steps requested so far. Let the queue
   drain before leaving the drive to include those steps in the run.
3. Press F to finish the recording and keep driving. Returning to the menu,
   restarting, replaying, finishing the drive or quitting also closes it.
   Wait for the export confirmation or clean process exit before moving
   files. K still saves a separate command tape. The recording option stays
   selected for the next drive.

Each `episode-*` directory appears in the same location as saved tapes
or under `--runs-dir`. [Episode files](trial.md) contain pre-command front
camera JPEGs and every control tick. The player can be looking at any
angle. Each sampled row identifies this view. The JPEG contains the car's
front observation. It excludes the HUD and any spectator camera.
`sourceTimeUs` and `availableTimeUs` are simulated capture and earliest
modeled delivery times. To build causal training examples, join each
command only to frames available by its decision time. Unobserved ticks
have null image references. Keep evaluator labels and the tape separate.

The live recorder finalizes automatically at 20,000 ticks, 4,096 images or
about 128 MiB of compressed data, whichever comes first. A run that
outlasts the recording can still be saved as a command tape. Live JPEGs
are buffered until export. An abnormal exit may lose them. Use a fresh
output location with space for both frames and timeline metadata.
