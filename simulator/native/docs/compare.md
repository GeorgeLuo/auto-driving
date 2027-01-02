# Compare camera-only policies

`tools/compare.py` drives the usable cases of a [map check](check.md) with up
to four policies. Every policy starts from the same place, sees the same
first image and decides at the same times. Each drive stays on disk as a
tape that you can replay. `native-sim-compare` replays all of them, measures
what happened and shows where the policies differ.

## Try it

From the repository root, [build](../README.md#build-and-run) the tools and
check some starts. The comparison needs Python 3.10 or newer and no packages.

```sh
cmake -S simulator/native -B simulator/native/build -DCMAKE_BUILD_TYPE=Release
cmake --build simulator/native/build --target native-sim-check native-sim-lockstep native-sim-compare native-sim-replay
build=simulator/native/build
tools=simulator/native/tools
cat > mounts.json <<'END'
{"version": 1, "common": {"image": {"width": 160, "height": 120}},
 "factors": {"mount": {"level": {"patch": {"camera": {"pitchDownRadians": 0.03}}},
                       "down": {"patch": {"camera": {"pitchDownRadians": 0.3}}}}}}
END
"$build/native-sim-check" simulator/native/maps/s*.json --plan mounts.json --output checks
python3 "$tools/compare.py" "$build/native-sim-lockstep" checks/report.json \
  "$tools/policies/straight.py" "$tools/policies/seek_floor.py" --output comparison
```

Open `comparison/overview-1.jpg` to compare the paths from each start.
The first policy is the baseline for the others. To compare the reconstructed
camera views at the first different command, [open the
directory](testbench.md) in the desktop lab. For your own maps and
conditions, [write a plan](check.md#write-a-plan) for the check.
With the [packaged app](lab.md#research-without-a-source-checkout), pass
`"'$app' native-sim-lockstep"` as the simulator. The Python files come from
the repository.

## Write a policy

A policy is a Python file that defines `policy`. It takes one `Observation`
and returns one `Action`, as in the [lockstep example](lockstep.md#write-a-policy).

```python
"""Follow the floor with a slower hand."""
from lockstep import Action, seek_floor


class Smooth:
    def __init__(self):
        self.steering = 0.0

    def __call__(self, view):
        self.steering += 0.25 * (seek_floor(view).steering - self.steering)
        return Action("forward", self.steering, 0.6)


policy = Smooth()
```

Each drive starts a new process. Module state starts fresh. Files the policy
writes persist between drives. The file can import modules beside it and
installed packages. Diagnostic output goes to a log. Name a policy with
`NAME=FILE.py`, which also lets you compare two versions of one file.

Any other program can take part as `NAME=COMMAND`. It reads one line of JSON
and then `bytes` bytes of RGB pixels from standard input, and answers with one
line on standard output. Return one action per observation, with three
distinct fields. The reply must fit in 4,096 bytes including the newline.
Use finite JSON numbers for steering (−1 to 1) and throttle (0 to 1).
Use forward, reverse or none for motion. Exit with status 0 when input ends.

```text
< {"type":"observation","frameIndex":0,"simulationTimeSeconds":0.0,"simulationTimeMs":0,"width":160,"height":120,"bytes":57600}
< (57600 bytes)
> {"motion":"forward","steering":0.25,"throttle":0.6}
```

## What a policy can know

A policy gets images, their size and [simulated time](lockstep.md#timing).
The runner keeps the case name, map, seed, settings, contacts, other policies
and earlier results off the policy pipes and command line.

**Run only trusted policies**, including for a dry run. There is no
sandbox. A policy runs under your account and can access your files and
environment. The runner records custom commands in the comparison directory.
Keep sensitive information out of command arguments.

## Choose the workload

Every case is driven by every policy, `--repeats` times. The number of drives
is printed before the first one starts.

| Option | Meaning | Default |
| --- | --- | --- |
| `--case NAME` | Drive only this case. Repeat for several | All usable cases |
| `--decisions N` | Images and actions in each drive | 60 |
| `--steps N` | Simulation steps that an action lasts | 4 |
| `--delay N` | Steps before a new action takes effect | 0 |
| `--repeats N` | Drives of each case and policy, from 1 to 10 | 2 |
| `--timeout S` | Wall seconds per policy exchange, including shutdown. Loading can overlap the first observation | 30 |
| `--max-drives N` | Refuse a larger workload, up to 2,000 | 200 |
| `--dry-run` | Load each policy with empty input and check the first JPEGs without driving | |

One comparison takes at most four policies and 5,000,000 steps in total. It
refuses to start if a map or camera setting changed since the check, if this
build draws another first image, or if a policy does not load. This tests the
first JPEG only. Use the same build and assets for all stages.

## Read the results

```text
64 drives, none failed. All repeats are identical
  straight  contact in 16 of 16 drives
  smooth    contact in 7 of 16 drives. Contact only with straight from 9, only with smooth from 0 of 16 common starts

switchyard, 4 cases
  straight  contact in every case, first at 2.63 to 3.27 s. Drove 3.49 units, closest gap 0.00
  smooth    contact in 1 of 4 cases (drive=ideal, mount=down), first at 3.73 s. Drove 4.43 to 5.33 units, closest gap 0.00 to 0.41
```

A policy counts once per start if **all** its scheduled drives completed,
replayed and agreed. A comparison with the baseline requires both policies
to qualify from the same start. One repeat gives a result with repeatability
untested. See the individual runs in the report for excluded evidence.

Levels in brackets identify the conditions for that outcome, as in a
[check](check.md#read-the-results). **Contact** means that something limited
a step. **Closest gap** measures the horizontal clearance to a solid or room
edge at spawn and after each step. A contact counts as zero gap, even if a
loose object slides away immediately. Times are simulated seconds and
distances are map units. None of this says whether a route was completed.
A car that stands still has no contact either, so look at the distance too.

| Message | Meaning |
| --- | --- |
| `FAILED` | The policy ended early, took too long or gave an invalid action. The tape holds the drive up to there. Other drives go on |
| `NOT REPEATABLE` | Repeats differed in controls, observation digests or how the drive ended. Check inputs, randomness and other policy state |
| `INVALID EVIDENCE` | A tape is missing, changed, out of schedule or does not replay exactly with this build. It counts for nothing |
| `PARTIAL`, `NOT RUN` | The comparison stopped early. Cases run one after the other, so finished ones still have all their pairs |

To stop a batch, press Ctrl+C once. The runner waits for the current
simulator and policy to shut down before it discards the unfinished drive.
Completed drives remain on disk. Run the verifier below to check the partial
report. A process killed outright may leave unfinished files.

The exit status is 0 if all drives completed, replay and repeat, 1 if not and 2
if the comparison was refused or interrupted.

The overview shows evaluator geometry at spawn with north up. A pale car
marks the start. The baseline has a wide line. Each eligible drive has a
coloured outline at the end and red dots where contact began. The caption
shows distance and first contact time. A clear drive may have stayed still.
Loose objects appear at their start locations. Cases on the same layout
with matching paths and contacts can share a picture.

## Use the evidence

| File | Content |
| --- | --- |
| `tapes/CASE/POLICY-1.json` | One [drive](replay.md#format-and-reproducibility) per repeat |
| `report.json` | Measurements of each drive, repeats, and pairs with the baseline |
| `overview-1.jpg` | Paths and first contacts for eligible drives |
| `runs.json` | Schedule, policies, conditions, failures and digests, written after every drive |
| `timing.json` | Wall clock times. They differ from run to run and appear nowhere else |
| `logs/` | Last 64 KiB of diagnostics per drive, including policy tracebacks |

```sh
tape=comparison/tapes/switchyard,mount=down/seek_floor-1.json
"$build/native-sim-replay" "$tape"                          # verify one drive
"$build/native-sim-compare" comparison                      # verify all of them again
```

`"$build/chase-lab" --inspect comparison` shows two policies side by side,
with both cameras on one clock. See [how to investigate a
comparison](testbench.md).

`"$build/chase-lab" --replay "$tape"` plays a single drive instead. **1** selects
Front and **Exposure step** marks a frame from the policy's sampling grid. **A**
and **B** there are never two policies. They are this tape under two physics
settings. To export the images of a drive, use [`native-sim-trial`](trial.md).

`native-sim-compare` checks each tape's schedule and physics trace. It also
compares the report and overview pages byte for byte on a rerun. It leaves
existing files alone. `--output` must be new as well.

`digest` in `runs.json` covers every image, time and action of a completed
drive, and `firstImageSha256` covers the decoded first image. For each eligible
pair, `pairedWithBaseline` gives the first step time when the controls sent
to the car differed, after the scheduled delay. The car's response can take
longer. It also gives the separation over all common steps. An ineligible
pair has a null entry.

Verification compares the runner's image digests across drives. It does
not regenerate those images or authenticate
the record. To inspect the pixels, export with a stride equal to `--steps`.

Python policies are recorded by file name and SHA-256. The runner rechecks
the map and policy file before and after each drive and stops on a change.
It does not track imports, programs specified as commands or other files.

Keep the directory on the evaluator's side. It contains maps and results.

## Repeatability and cost

On the same build and assets a deterministic policy should repeat the tapes,
report and overview. Policy logs may contain varying diagnostics. Wall
times are recorded separately. In one Linux Release run with a single
render thread, 32 drives of 22 decisions took 22.9 seconds including
preflight and reporting. Switchyard and Studio ran with Ideal and RC,
Standard and PiCar at 160×120. Verifying the reports again, including
replay and drawing, took 0.31 seconds.
