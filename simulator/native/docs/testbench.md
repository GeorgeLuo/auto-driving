# Investigate a policy comparison

Use the desktop lab to find which starts lead to different commands,
compare the reconstructed camera views and follow both drives on one clock.
First [run a policy comparison](compare.md) to create a directory of tapes.
Then open the directory with the [desktop build](lab.md#install-and-launch).

```sh
"$build/chase-lab" --inspect comparison
```

With the [packaged app](lab.md#research-without-a-source-checkout), use
`"$app" --inspect comparison`. Each tape includes the map. The inspector
needs compatible assets, but no source checkout or policies. It reads the
comparison without running any of its programs or changing its files.

## Find a case

The list compares two policies. **Tab** or a click on another pair changes
them. Each row is one start, with columns for the factors that vary.
When space runs out, select a row to see more conditions in the summary.

- An outcome gives the distance and the first contact, as in the
  [report](compare.md#read-the-results). A red dot marks contact. Gold marks
  a drive that does not count.
- **Differ at** is the simulated time of the first different command.
  **Apart** is the largest distance between the two cars at the same step.
- **Most different first** starts with the cases in which only one policy had
  contact, then those with different commands. Excluded cases follow, and
  cases with the same commands come last. Each kind begins with the cars that
  got furthest apart. **O** restores the order of the check.
- The boxes above the list show one kind only. Left and Right go through them.

The selected case shows the paths of eligible policies over the starting
layout. Loose objects stay at their initial positions on the plan. The camera
and clearance measurements follow their motion. The summary includes
warnings, reasons for exclusions and conditions that affect contact. Long
entries can be shortened. See the comparison report for the full results. Tapes are replayed in the background. You can open a
case as soon as it has a result.

## See where two drives part

A case opens at the **first different command**. Both cameras share one clock.

Step *n* is the state after *n* steps. The command shown there controls the
way from *n* to *n* + 1. At the first different command,
both cars have followed identical inputs from the same start. Look at the
image step under each camera before interpreting the command. For example,
with exposures every four steps and a delay of two, at step 17 the policy
has seen the image from step 16 but the car still follows the command from
step 12. The next command takes effect at step 18.

| Under each camera | Meaning |
| --- | --- |
| **Image 25 of 50**, step 96, 2 steps ago | The latest image that the policy had received, when it was taken and how old it is |
| **Command** | Steering and throttle sent to the car. **was** gives the command before, if it changed here |
| **from image 25** | The image that led to this command. During a [decision delay](compare.md#choose-the-workload) it is **still from image 24**, even though the next one has arrived |
| **Response** | Steering and speed of the car after the step that ended here. An RC servo and motor follow a command with a lag |

The bar below each picture shows the steering, with left on the left. The
filled mark is the command and the ring is the response.

Gold marks what only the evaluator knows, such as the outcome, the plan and
the distance between the cars. None of it is ever drawn on a camera picture.
On the clock, ticks at the top are images, the pale line is the first
different command and red marks contact. Only the first contact of a drive
crosses the chart. **Details** adds the camera settings, more digits, the
clearance and the pose. A thin line then shows the steering of the car beside
its command.

## Controls

| In the list | |
| --- | --- |
| Up, Down, Page Up, Page Down, Home, End, wheel | Select a case |
| Enter, double click | Open it |
| Left, Right | Show another kind of cases |
| Tab, O | Next pair of policies, other order |

| With two drives | |
| --- | --- |
| D | First different command, or the first ending if the commands agree |
| C | Next contact of either drive, then the first one again |
| Left, Right | One step |
| Page Up, Page Down | One image |
| Home, End, click or drag on the clock | Any step |
| Space, S | Play or pause, change the speed |
| Up, Down | Previous or next case of the list, at its first different command |
| Tab | Next pair of policies |
| R | Compare the repeats of a policy that did not repeat |
| V | Cameras at this step instead of the images received |
| I | Details |
| Esc | Back to the list |

F1 or **Controls** lists the actions of a page. Every button has a key.

## What the pictures are

A tape holds commands and camera settings, but no pixels. The app replays the
commands and renders each picture again with the lens, size, JPEG quality and
[rendering](camera.md#picar-rendering) of the tape, at the recorded step and
with any [object](object-motion.md) that the car had pushed by then.

| Label | Meaning |
| --- | --- |
| **Reconstructed**, green dot | A recorded exposure step. The reconstructed **start** image matches the recorded SHA-256 digest |
| **Reconstructed**, grey dot | The same, before the start image has been checked |
| **Start image differs** | This build draws another start image than the recorded one. Do not rely on these pictures. Use the build and assets of the comparison |
| **Preview**, not sent to the policy | The camera between two images, after pressing V |
| **Waiting for the next picture** | The new picture is being made. The old one stays under its own step |

Only the start image has a digest of its own. The digest of a whole drive also
covers its later images, but this view does not check it. Treat them as
reconstructions.

**Images same** or **different** compares the pixels of the two pictures.
Policies can give the same command for different images and the other way
round. The view shows what went in and what came out. It cannot show why a
policy decided as it did.

## Excluded and identical drives

A policy whose drives failed, lack valid evidence or differ between repeats
has [no result](compare.md#read-the-results). The list says so and never
counts it as a drive without contact. You can still open what the policy left
behind. A failed drive can end on an image with no action, or before any image. If the
repeats differ, press **R** to see the first two that do, from their first
different command.

Two policies with the same commands have no first difference. The view opens
at the start and compares the recorded drive digests when available. Each
digest covers images, simulated times, commands and the decision schedule.

## Feedback

Press **F2** to [annotate](feedback.md) either page. The report names the
case, policies and step. Once the replay reaches that step, the report also
includes each available tape as `left.json` or `right.json`. The list and a
replay still seeking to the selected step have no saved simulation state.

`--verify-feedback` checks the saved screenshots and replays the included
tapes without the comparison directory. It checks the camera settings,
exposure and command timing, previous and current controls and each car's
state. It does not authenticate a policy or verify every reconstructed pixel.
Screenshots and reports can identify cases and policies. Review them before
sharing.

## Cost and limits

The inspector reconstructs one image at a time and keeps a 64 MiB cache.
Playback can skip steps when rendering falls behind. When seeking, a
previous image can stay visible with its own step and a waiting label.
Pause and use the arrow keys to examine individual steps.

The record can list up to 2,000 drives and a tape can last an hour. The first
visit to such a drive takes some seconds. Unusable cases of the check have no
drives and are only counted. There is no search by name.

Add `--smoke-test` to go through up to four cases without a window, for
example on a build machine. It prints a single JSON document to standard output.
With `--runs-dir` it also saves one feedback report and prints the path to
standard error. A failed save makes the command fail.
