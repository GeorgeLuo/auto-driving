# Feedback reports

Press **F2** or click the pen in the upper right over a menu, a drive, a replay, a watch
or the [slice inspector](inspect.md). Ctrl/Cmd+Shift+F also works. Chase Lab
holds the current view for drawing. In a local drive or inspection it stops
advancing time without sending a pause or neutral command. On a watch it
holds **only this display**. The host and other clients can keep driving.

Start drawing immediately, or open the **Pen** selector for tools and colors.
**Move** switches corners. The tools disappear during a stroke. A press
outside the menu starts a mark at that point. To mark the selector's own
position or see the export without controls, use Tab or right-click.

| In feedback | Action |
| --- | --- |
| Drag / P | Draw with the pen. |
| T, click, type, Enter | Place a label. Use the arrows, Home, End, Backspace and Delete to edit. Escape cancels the draft. |
| 1–5 or a swatch | Select a color. Use the swatches while typing. |
| Ctrl/Cmd+Z, Ctrl/Cmd+Y | Undo or redo one mark. Ctrl/Cmd+Shift+Z also redoes. |
| Tab or right-click | Hide or restore tools. Preview shows a nonblank draft without its caret. |
| Save or Ctrl/Cmd+S | Commit a nonblank draft and save a new report. Continue editing for a second export. |
| Close, F2 or Escape outside a label | Leave feedback and discard the working marks. |

Press driving keys again after leaving. Held keys are cleared on entry so
a release inside the editor cannot leave the accelerator down. Previously
requested single steps stay queued. Editing never draws into camera RGB,
[JPEG episodes](trial.md) or agent observations.

## Reproduce an example

Set `app` to the [desktop executable](lab.md#install-and-launch). On macOS
a terminal next to the app can use `app="Chase Lab.app/Contents/MacOS/Chase Lab"`.
Use a new directory for this synthetic example.

```sh
demo=$(mktemp -d)
"$app" --smoke-test --runs-dir "$demo"
"$app" --verify-feedback "$demo"/feedback-*
"$app" --feedback "$demo"/feedback-*
"$app" --replay "$demo"/feedback-*/tape.json
```

The scripted drive selects Switchyard, material seed 852, wood, the raised
pad and a 200 ms start delay. At 60 Hz, the first 12 powered steps stay
still. The first movement is step 13. At step 30 the script draws an arrow
and labels the gap in the command and travel trace. Verification checks both
images, rebuilds the drive from spawn, verifies its trajectory and compares
the 30 requested and applied control pairs. The macOS build artifact includes
the two screenshots from this check in `Feedback/`.

`--feedback` opens the two saved images and the recent interaction timeline.
Use **Original** and **Marked**, click the image or press Space to compare.
Click **Full view** or press F for the image alone. Click again or press F
to return. Open **Controls** with F1 or /. Click an event,
scroll, use the arrow keys or page through the history. Home and End jump to
the ends. **All inputs** or T includes control samples. Selecting an event changes the details
below the image. The image always represents the export instant. Escape closes
the review. Use `--replay` on the tape for a moving local replay of A.

## What the report contains

Exports go to a fresh `feedback-*` directory under `--runs-dir` or the
[normal drive save location](lab.md#repeat-a-run-and-compare-one-change).
Wait for **Saved** before closing. A failed export leaves the marks editable.
Keep the directory together. All files are **non-sensor** evidence.

| File | Contents |
| --- | --- |
| `view.png` | Full drawable before the ink pass, including the HUD and any letterboxes. |
| `annotated.png` | Same back buffer with ink, before the editor controls, cursor and presentation. Both files are lossless RGB8. |
| `report.json` | Version 1 capture, view, annotation document, state and interaction history. |
| `tape.json` | Local drive, sprint or replay only. A's commands from spawn through the capture, including an empty prefix at spawn. |
| `left.json`, `right.json` | [Policy comparison](testbench.md) only. The full tape of each available drive once replay reaches the selected step. |

### Coordinates, clocks and inputs

- `capture` identifies the run, frame, physical and logical dimensions,
  and session times in microseconds at entry (`openedUs`) and export
  (`sessionUs`). `annotations.items` is in paint order.
  Coordinates use the 1280 × 800 logical canvas with the origin at top left,
  X right and Y down. A stroke has RGB color, width and points. A label has
  RGB, size, click anchor and text. Labels fit inside the canvas. Use the
  PNGs for exact raster placement, especially at fractional scale.
- `view` records the current page and choices. During a run it identifies the
  angle, known floor or ground truth, zoom, comparison side, trace, pause,
  pending steps and recording status. Its options describe the menu presets.
  In the [map editor](maps.md#edit-on-the-desktop) it names the panel, the
  selected value and whether the car fits. If it does not, `scene` holds the
  map, because there is no start to check.
  For a replay or watch, use `state` for the actual world configuration.
  `view.zoom` records the preset (1, 2 or 8). New reports include
  `view.mapMagnification` for the actual scale relative to the overview.
  The clearance preset adjusts for vehicle size.
  `view.camera` is the requested angle. `view.image` identifies what was
  actually displayed and is null until the first image arrives. In new
  reports the image includes its own camera, size, scenario, epoch,
  revision, simulation time, frame, vehicle pose and camera optics.
  `source` is `camera-rgb` for a local front image, `local-rgb` for a
  locally rendered remote front image and `ground-truth` for spectator
  angles. For front images, `view.image.rendering` names the displayed
  rendering. PiCar and lockstep tape cameras display decoded RGB and
  record `jpegQuality` too. After a lockstep front view finishes switching,
  `tapeCamera` identifies whether the taped settings are in use.
  `exposureStep` is true only on A at a recorded observation step with
  those settings. The picture is re-rendered.
  `surfaceVersion: 2` marks the detailed PiCar renderer. `objectRevision`
  counts translations up to the displayed frame. It can differ from the
  current scene during a transition after impact.
  These can differ from the requested options during a switch. The optics
  include the effective vertical field and `fisheyeFovDegrees` (0 for the
  map's conventional lens). Older reports can lack these fields.
  A `held` picture still applies at an unchanged pose. A
  `transition` picture belongs to the previous source. An older frame
  with `current` false can also reflect an in-progress render of motion.
  Read the image's own metadata before aligning it with control samples.
  A picture from a different epoch or revision is excluded from trajectory
  verification for the active world.
- `timeline.entries` merges the latest 512 interaction events and 600 local
  ticks or observer samples. `omittedInteractions` and `omittedSamples` count
  discarded rows. Entries can include earlier runs in this window. Only
  the current local run’s samples are verified. Order by `id` within the session. `sessionUs` measures time
  since opening the interface, including time spent editing. `run` separates
  resets and sessions within that window. `frame` is the current completed
  step or inspector index. A step request precedes its tick, which carries
  the **resulting** frame, simulation time in seconds, requested input and
  applied input for A and, if active, B. Pair frame N with episode row N−1.
  Steering is normalized, positive left. Direction flags and throttle
  magnitude describe signed demand or applied motor duty.
- The editor records semantic actions such as opening, pointer clicks,
  undo and export separately from controls. It does not save global input,
  raw keystrokes, canceled label text, the redo stack, clipboard contents,
  dropped paths or network addresses. Everything visible in the app and
  every committed label can appear in the PNGs. Review images, scenario
  identifiers and settings before sharing. Nothing is uploaded by the app.

### Reconstruction limits

For a local cut, `state` gives scenario, seed, pose, active configuration,
timing, last motion outcome, actuator state and the executed tape evaluator.
Requested input on the last tick can differ from current input after a
pause. In an A/B replay `displayed` identifies the selected side. The verifier
applies B's fidelity changes to the same A commands and checks both outcomes
and separation. A preview reconstructs the configured spawn. Use compatible
assets, physics and arithmetic. This verifies the captured prefix, independently
of any unseen future commands. In replay, `view.sourceReplayVerified` records
the original replay verdict separately and is null until that replay finishes.
Timers, background queues and the OS event
loop are not resumed.

A watch contains sampled observer evidence only, even with `--listen`.
The requested command is unknown and `state.verified` is null in the check
result. There is no tape, interpolated history or claim to restore the host.
In the inspector `state` is null. The report records slice bounds, selected
index, playback state, tab, displayed control summaries, image indices and
JPEG checksums when available. Original recordings are needed to inspect
other frames. A connection in progress has no world state.

With two drives of a [policy comparison](testbench.md), `state` holds the
schedule, camera, first different step and for each side the image and source
steps, the commands before and after, and the car at `frame`. The verifier
replays both tapes and rebuilds all of it. `view` names the case, policies and
drives, and gives the step and a checksum of each picture on the screen.
`current` is false for a picture that was about to be replaced. The list of
cases and a replay still catching up have no state. The verifier checks the
saved PNGs and the timing of displayed frames. It does not re-render the
camera to verify the pixels.

Reports support 128 marks and 4,096 points including anchors, with up to 48
printable ASCII characters per label. Each PNG is limited to 8,192 pixels per
side, 20 million pixels and 64 MiB. The JSON report is limited to 8 MiB.
Keep original files. The reader expects
the emitted PNG layout. FNV-1a checks on RGB bytes and compact JSON detect
accidental changes only. They cannot establish authorship or authenticate
a recording.
