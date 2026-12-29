# Chase Lab

Choose **Free Drive**, press Enter and steer with WASD. Try **Survey Sprint**
to map free floor in 45 simulated seconds. Both use the native Chase vehicle,
collision model, scenes and software renderer. The menu, observer cameras
and HUD run locally. A normal drive opens no network listener.

## Install and launch

Use the [macOS app or build instructions](../README.md#chase-lab-desktop).
The macOS workflow distributes the whole app, including its libraries,
maps, assets and notices. Use the artifact that matches your Mac. You can
copy the app outside the source tree and open it in Finder. A build on a
different Mac can target that Mac's architecture. The app has no signing
identity or notarization.

For a Linux build with the [native dependencies](../README.md#build-and-run)
and SDL 2.0.18 or newer, run the following from the repository root.

```sh
build=simulator/native/build
cmake -S simulator/native -B "$build" -DCMAKE_BUILD_TYPE=Release -DNATIVE_SIM_LAB=ON
cmake --build "$build" --target chase-lab native-sim-replay --parallel 2
app="$build/chase-lab"
"$app"
```

Move the Linux binary with its sibling `Resources` directory. Linux uses
the system SDL2 and JPEG libraries. For command-line examples on macOS,
set `app="simulator/native/build/Chase Lab.app/Contents/MacOS/Chase Lab"`
or point it into the relocated app. To check the resources and presenter
without a visible window, run `"$app" --smoke-test`. On macOS this creates
a hidden window with the system video driver. On a Linux machine without
a display, use `SDL_VIDEODRIVER=dummy "$app" --smoke-test`. A successful
run reports completion after the rendering threads and SDL shut down.

## Controls

Click menu rows or use W/S or the up/down arrows, then Enter. In **Options**
use the chevrons, A/D or left/right. Type up to three digits on **Seed**.
Esc accepts the settings and returns to the menu. Esc at the menu quits.

| In a drive | Action |
| --- | --- |
| W / S, A / D or arrows | Forward / reverse and left / right. At 60 Hz, steering takes 12 ticks to go from centre to full lock and 8 ticks to return. |
| Shift, Space | Hold Shift for 32% throttle. Space stops and centres steering. |
| P, period | Pause or play. While paused, hold the desired controls and press period to step one tick. Losing focus pauses a local run and clears keys. |
| 1, 2, 3, 4 | Front camera, follow, north-up overhead, rear. C, Tab or a click on the image cycles views. |
| M, Z | M or a click on the map switches the known floor and ground truth. Z switches the fixed overview and a 2× view centred on the car. |
| T | Show or hide the last four simulated seconds. A click on the instrument panel also toggles this trace. |
| R, L | Restart the current mode from spawn, or replay the drive from the beginning. |
| K | Save the recorded commands through this step. At the menu K saves the last run. |
| Esc | Return to the menu with the run available for replay. Save before starting another drive or quitting. |

Choose from five courses starting with [Switchyard](../maps/switchyard.json).
The desktop uses each map's filename stem as its scenario ID to distinguish
the two showcase variants. The desktop seed (initially 7) sets
`materials.seed`. It changes procedural patterns that use that seed. It
does not randomize the layout. **Floor** changes appearance. **Raised pad**
adds a traversable platform. **Start lag** delays motor engagement. See
[model details, units and limits](fidelity.md).

## Reading the drive

The main step counter, timer and instruments follow simulation time. Local
drives use fixed steps with at most eight catch-up steps per display update.
A long stall slows the run without skipping commands. **Render size** sets
the desktop image resolution. Reduce it for faster refresh. The display can
skip intermediate poses while rendering. **Image** identifies the rendered
step. **Held** means the same view still applies at a later step.

- **Camera RGB** is the front camera before JPEG at the selected resolution.
  Other views and previews show explicitly labelled ground truth. The car
  model and observer lighting exist only in display copies of the scene.
- **Known floor** accumulates a [virtual planar scan](survey.md) registered
  with exact pose. Dark cells are unknown, teal is observed free floor,
  gold marks returns, and the white trail follows your recent path. This
  is a privileged diagnostic independent of camera perception. **Ground
  truth** shows the room perimeter, collision boxes and raised pad. Switching
  layers never changes the scan, score, sensors or vehicle.
- **U** means a Chase world unit (roughly a metre). Speed in U/s uses the
  last step’s signed planar travel per simulated second. The direction label
  shows the command.
  The trace compares commanded throttle (gold) and travel as a fraction of
  full speed (teal). Red bands mark contact-limited steps. Steering is
  positive left. Lift is in U, body pitch in degrees and delay in simulated ms.
- **Survey Sprint** scores one point per observed free square U, minus two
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
   Start Free Drive. Pause with P, hold W and advance with period. At 60 Hz
   the first 12 powered steps are stationary. Step 13 moves. By powered step
   30 the car is on the pad. Press T to inspect the response and K to save.
3. Return to Options, set just lag to 0 and choose Replay. **A** uses the
   recording. **B** applies the current floor, pad and lag to the same map,
   seed and step-by-step commands. B exists only when these settings differ.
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
and never pauses the server on focus loss. **WS command** is the last
applied command sequence. Contacts report the latest sampled step.
Coverage and trails sample the states the window actually observes, so
skipped frames can change them. A new simulation epoch clears the survey.
The HUD, exact pose and extra views stay out of the camera feed. Use the
standard headless server for unattended timing runs to avoid display work.
