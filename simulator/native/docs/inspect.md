# Inspect recorded decisions

Press **F2** to [annotate a slice](feedback.md). The report preserves the
exact displayed frame, comparison columns and current tab. No extra data
is written to the recording.

Open a recording directory in the [desktop lab](lab.md). Inspection reads
local files only. It never starts the simulator or runs a recorded plugin.
The directory of a [policy comparison](compare.md) opens in
[its own view](testbench.md) instead.

```sh
lab=simulator/native/build/chase-lab
"$lab" --inspect player --from 24 --count 90
"$lab" --inspect comparison
"$lab" --inspect player --compare comparison/a --from 30 --count 36
"$lab" --inspect recorded-run --count 180
```

Use a [player or lockstep episode, a fork](trial.md), a single branch, an Automa host
run recording, or an Automa plugin inspection recorded with `--record`.
`--from` is the absolute simulation step in the lab and the zero-based
entry position in Automa. Zero selects the first available common lab step.
`--count` defaults to 180, accepts 1 through 2000 and clips at the end.
A fork root opens both branches at the cut. Use individual branch directories
for an explicit comparison. Matching frame indices and capture timestamps
are required. Matching clocks alone do not establish equivalent scenarios.

## Playback

| Input | Effect |
| --- | --- |
| F1, / or Controls | Show actions for this slice. Click outside or press Esc to dismiss. |
| Space | Play or pause. Play at the end restarts the slice. |
| Left / Right | Pause and step one record, even at repeated capture times. |
| Page Up / Page Down | Jump ten records back or forward. |
| Home / End | Jump to the first or last record. |
| Click or drag on the timeline | Pause and seek to the closest recorded time. |
| S | Cycle speed through 1x, 2x, 4x, 0.25x and 0.5x. |
| 1 through 9, Tab or click a tab | Select the same subsystem for both sides. |
| Up / Down or mouse wheel | Scroll the output excerpt. |
| Esc or window close | Leave the inspector. |

Playback starts paused. The time beside the frame number is the absolute
capture or simulation time in milliseconds. The timeline shows elapsed seconds since the first selected
row. Image ticks sit above the bar for A and below for B. Red marks show
evaluator-reported contact limits. When all timestamps coincide the scrubber
uses record order. Playback can skip intermediate displays to follow the clock.
Step manually to examine every decision.

For lab exports the camera shows the front exposure from the selected row.
Between sparse samples **Held** gives the index of the preceding image within
the slice. The Camera tab follows that image. Controls and outcomes always
refer to the current step. A slice starting in a sampling gap has no image
until its first sample. Recorded images can come from a different view and
delivery time than the player's screen. Look for `playerView`, `sourceTimeUs`
and `availableTimeUs` in live recordings. The latter two use simulated
microseconds. Re-rendered images are reconstructions from a drive tape.

## What the panels mean

- **Camera** shows exposure metadata and available context, including
  capture sequence and changes to prior control history.
- **Perception** through **Action** show
  the six Automa cycle steps. Each tab includes its available output, reason,
  step duration and plugin timings. A dash pair means unavailable. The
  header reports total cycle time when recorded.
  The Proposal tab summarizes up to three candidates. A lone candidate's
  reason is labeled separately from the plan selector's decision.
  Lab branches expose a proposal and a controller decision. Their Action
  time converts measured `decisionUs` to ms. The inspector never fills in
  missing model steps or invents player reasoning.
- **Proposed** is the lab proposal or Automa action authority's proposed
  command, falling back to the plan command. **Requested** is the lab
  command or Automa control (authorized output). **Applied** is the lab
  transition input or the host application when `applied` is true.
  Steering and throttle are normalized. Automa steering is positive right
  and throttle is signed. Chase steering is positive left in forward motion.
  Lab throttle uses magnitude with FWD or REV. See [episode units](trial.md).
- **Delivery** exposes application details. On a Chase host look for the
  acknowledged effective frame, sent steering and throttle semantics. A
  host can convert steering sign or send only the direction of travel.
  The host application confirms delivery. The receipt does not measure
  steering servo position, drivetrain response or resulting motion.
  Observe-only requests have no confirmed applied values. The preceding
  control history is separate from this cycle's application. When available,
  delivery minus completion is the difference in recorded host timestamps
  (`delivered_at_ms - completed_at_ms`), independent of cycle duration.
- **Evaluator only** shows the simulator's after-step X/Z, speed, signed
  travel, yaw change, startup lag and contact limit. Position and travel
  use world units, speed uses world units per simulated second, yaw uses
  radians and lag uses milliseconds.
- **SLAM** is reserved for explicit `slam` or `slam_output` fields on
  a host row, memory or observation. A top-level `known_map` is labeled as stipulated. The lab
  provides a simulator map and evaluator truth. Neither is a SLAM estimate.
- In a comparison, **Same JPEG** means byte equality for the two current
  images. A held image or missing data leaves this check unavailable. At a
  fork the cut image should match. Later images reflect independent feedback.
  Use `native-sim-trial` for tape verification and quantitative fork metrics.
  Inspection alone cannot establish the provenance or accuracy of a recording.

## Supported local artifacts and limits

- For `automa hosts run --record` use the exported run directory with
  `manifest.json` (schema `automa_recording_manifest`) and its
  `manifest.jsonl`. Only newline-committed rows count. Frames may have
  nonconsecutive indices and variable intervals. For an offline
  `automa plugins inspect STEP SOURCE --record` use the directory with
  inline `frames` in `manifest.json` and optionally `report.json`. Filtered
  reports join by position and frame identity. Step selections alone grant
  no output. The reader ignores uploaded source, generations and live streams.
- Lab schema version 1 uses `manifest.json`, `observations.jsonl` and
  optional `evaluator.jsonl`. It joins on absolute step and requires
  evaluator classification `non-sensor`. A fork opens `a/` and `b/`.
  The two sides must use the same recording family and agree on each
  selected index and timestamp (within 0.0001 ms). Use separate inspections
  for runs with independent clocks.
- Use stable local directories. Manifest and report files are limited to
  8 MiB each. The reader scans at most 250,000 prefix rows and 128 MiB per
  stream through the selection. JSON lines are limited to 2 MiB. JSON
  depth must stay below 40 with at most 400,000 parser events per document
  or row. Excerpts are bounded and retain ASCII case. Inspect the
  original data for full precision and longer plugin outputs.
- Camera bytes load on demand. Use single-scan color JPEG up to 4096 pixels
  per side and 8 MiB per image. Lab images use the step-derived name in
  `images/` and a per-image checksum. Automa images must be direct files
  in `frames/` or at the recording root. Unsafe paths and symbolic links
  inside a recording are rejected. Missing images, PNG and other unsupported
  codecs leave the recorded decision available with an image warning.
