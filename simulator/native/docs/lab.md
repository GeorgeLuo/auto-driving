# Chase Lab

Choose **Free drive**, press Enter and steer with WASD. Try **Survey sprint**
to map free floor in 45 simulated seconds. Both use the native Chase vehicle,
collision model, scenes and software renderer. The menu, observer cameras
and HUD run locally. A normal drive opens no network listener. Click the
pen in the upper right or press F2 to hold the view, annotate it and
[export and verify the report](feedback.md).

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

The same executable runs the server and three offline tools. Each takes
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
`--smoke-test` saves the 30-step scripted drive and a
[feedback example](feedback.md#reproduce-an-example). The next three commands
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
For a [remote session](remote.md), `"$app" automa-native-sim --port 5064`
starts a headless host on loopback. Run `"$app" --connect 5064` in another
terminal to observe it. Stop the host with Ctrl+C.

## Controls

Use **Controls** in the upper right, F1 or / for actions in the current
view. Click a bright row to run it. Dim rows identify keyboard or drag
gestures. Escape or an outside click dismisses the menu. Opening Controls
leaves the clock running. Pause first if you need time to look around.

Click menu rows or use W/S or the up/down arrows, then Enter. In **Options**
click **Track** or **Car + video**, or switch panels with Tab. Use the
chevrons, A/D or left/right to adjust the selection. Type up to three digits
on **Seed**. Done or Esc returns to the menu. Esc at the menu quits.

| In a drive | Action |
| --- | --- |
| F2 | Annotate the displayed frame. Ctrl/Cmd+S exports a report. Esc leaves feedback. |
| W / S, A / D or arrows | Forward / reverse and left / right. At 60 Hz, steering takes 12 ticks to go from centre to full lock and 8 ticks to return. |
| Shift, Space | Hold Shift for 32% throttle. Space centres the steering and sends neutral (stop in Ideal, coast in RC). |
| P, period | Pause or play. While paused, hold the desired controls and press period to step one tick. Losing focus pauses a local run and clears keys. |
| 1, 2, 3, 4 | Front camera, follow, north-up overhead, rear. C, Tab or a click on the image cycles views. |
| M, Z | M or a click on the map switches the known floor and ground truth. Z cycles the fixed overview and a 2× view centred on the car. Ground truth adds 8× on maps with circular footprints. |
| T | Toggle **Motion trace** and telemetry. You can also click the instrument panel. |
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

The timer, step counter and instruments follow simulation time. Local
drives use fixed steps with at most eight catch-up steps per display update.
A long stall slows the run without skipping commands. **View size** sets
the spectator resolution. Reduce it for faster refresh. The display can
skip intermediate poses while rendering. Open **Motion trace** for the last
four simulated seconds and the current settings. **Step** counts simulation
ticks. **Image** identifies the rendered step. **Held image** means that
the same view still applies at a later step.

- **Camera RGB** is the front camera before JPEG at the selected resolution.
  The remaining angles show explicitly labelled ground truth. The car
  model and observer lighting exist only in display copies of the scene.
- **Known floor** accumulates a [virtual planar scan](survey.md) registered
  with exact pose. Dark cells are unknown, grey is observed free floor,
  gold marks returns, and the white trail follows your recent path. This
  is a privileged diagnostic independent of camera perception.
  **Ground truth** shows the perimeter, collision footprints and raised pad.
  Switching layers never changes the scan, score, sensors or vehicle.
- To inspect a close pass in Switchyard, pause, select overhead with **3**,
  switch to **Ground truth** and use **Z** to reach 8×. The white silhouette
  of the car follows the [rounded chassis](rc.md#round-posts-and-clearance).
  **Circle gap** measures the distance to the nearest visible circular foot
  in U. A tangent can read 0.000 while moving. **Contact** signals that
  an obstacle actually limited the step. Returning to Known floor drops
  the close-up and its geometry.
- **U** means a Chase world unit (roughly a metre). Speed in U/s uses the
  last step’s signed planar travel per simulated second. The direction label
  shows the command locally and motor duty in the remote view.
  The trace compares commanded throttle (gold) and travel as a fraction of
  full speed (green). Red bands mark contact-limited steps. Steering is
  positive left. Lift is in U, body pitch in degrees and delay in simulated ms.
- **Survey sprint** scores one point per observed free square U, minus two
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
   recording. **B** applies the current drivetrain, floor, pad and lag to
   the same map, lighting, seed and step-by-step commands. B exists only when these settings differ.
   Press B to swap worlds. In ground truth the other path is gold. The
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
applied command sequence. Click **Details** or press I for telemetry. Contacts report the latest sampled step.
Coverage and trails sample the states the window actually observes, so
skipped frames can change them. A new simulation epoch clears the survey.
The HUD, exact pose and extra views stay out of the camera feed. Use the
standard headless server for unattended timing runs to avoid display work.

## Track, vehicle and sensors

In Options, click the tabs or press Tab to switch between **Track** and
**Car + video**. The six courses include [Studio](studio.md), a furnished
room with a window, colored lights and a mix of soft and sharp shadows.
Use **Scene** lighting for the authored map. **Fast** removes local lamps
and directional shadows when creating the scene. It leaves the obstacles
in place. View size changes the follow, overhead and rear display only.
The RC camera size controls the front RGB view and episode JPEGs. Wide
frames are letterboxed. The JPEG quality setting changes encoding, not
the uncompressed preview.

**Ideal** uses the original per-frame speed. [RC car](rc.md) adds motor
torque, drag, servo and traction constraints. Releasing the controls in
RC lets the vehicle coast. Pressing Space sends neutral with centered
steering. To brake, request the opposite direction. Release before the
reverse interlock expires to avoid backing up. The RC steering bar shows
the servo response and the gold marker indicates the target. The motion
trace compares the requested throttle with travel as a fraction of full speed.

Choose a [camera mode and modeled device](camera.md). The preview panel
shows the scheduled rate and estimated latency. The simulator applies
those delays to the front view. An observer angle, the known-floor survey,
and the true map are independent of this camera pipeline. Use the front
angle and hide privileged evidence from policies when evaluating agents.
See [remote viewing and agent control](remote.md) for separate processes.

## Record a player episode

1. Set **Record run** to **On** in **Car + video**. Select a camera
   resolution, device, rate and JPEG quality. Start a free drive or sprint.
2. Drive normally. **Rec** confirms capture. **Rec sync** means the
   camera worker is catching up. The simulated clock waits to
   keep exposures on their sampling grid. Lower the sample rate or resolution
   for a smoother drive. Use P and period to inspect individual ticks.
   **Queued** counts pending steps (up to 128). Each stores its keys and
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
