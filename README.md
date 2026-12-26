# Automa

Automa is a decision harness and command-line tool for vehicle automation.
Run a controller on the Chase simulator or a PiRacer, record what it saw and
decided, then replay the same inputs offline with a different plugin.

**Why did the vehicle turn?** Follow one frame from camera evidence to a
proposed maneuver, the selected plan, the command authorized by the controller,
and what the host actually delivered.

## How a decision works

Each frame goes through [six steps](autonomy/decision_cycle/cycle.py) in order.
The steps define what each plugin can contribute. The table follows the
default controller when it sees an obstruction.

| Step | Responsibility | Example |
| --- | --- | --- |
| [Perception](implementations/decision_cycle/perception/README.md) | Turn sensor inputs into evidence. | Locate the floor boundary in the image. |
| [Observation](autonomy/decision_cycle/observation/perception_summary.py) | Associate evidence with its source frame. | Keep the boundary and the frame it came from together. |
| [Memory](implementations/decision_cycle/memory/README.md) | Carry information across frames. | Retain recent evidence and expire old records. |
| [Proposal](implementations/decision_cycle/proposal/README.md) | Suggest candidate commands. | Steer away from a recent obstruction on one side. |
| [Plan](implementations/decision_cycle/plan/README.md) | Select or compose a command. | Choose the most confident active candidate, or idle if there is none. |
| [Action](autonomy/decision_cycle/action/selected.py) | Decide what the controller authorizes. | Pass the selected command through or use the `hold` plugin to authorize idle. |

Plugins keep history in [shared memory](autonomy/shared_memory.py). This lets
you replace a planner while retaining the perception and memory that informed
its choices.

The [execution runtime](autonomy/runtime/execution.py) controls delivery.
It checks control mode and frame age, rejects decisions that predate a change
of authority, and stops output when commands expire. An application receipt
confirms delivery at the vehicle interface. Actual motion needs separate
measurement.

## Setup

Run these commands from the repository root. CI uses Python 3.11.

```sh
python3 -m venv .venv
source .venv/bin/activate
python3 -m pip install -r requirements.txt
./cli/automa help
```

Activate the environment in each new terminal. The executable uses that
terminal's `python3`. Run `./cli/automa` on its own to open the browser
viewer. To work on the code, follow the
[test setup](tests/README.md) for the additional dependencies.

## Try a decision offline

Run the whole cycle twice on an image included in this checkout. Change only
the action plugin. Neither command connects to a vehicle.

```sh
frame=frontend/donkeycar/static/img_placeholder.jpg
./cli/automa plugins inspect action "$frame" --record
./cli/automa plugins inspect action "$frame" --plugin hold
```

Compare **Proposed** and **Authorized**. With the default `selected` plugin,
the proposed steering and throttle pass through. With `hold`, the proposal
stays visible and the authorized steering and throttle are both zero.
This image exercises the pipeline. Use your own camera frames to assess driving
behavior.

### Replay and compare

Set `recording` to the path printed after `Recorded:` by the first command.
Use the same recording to inspect another step or open the playback workbench.

```sh
recording=runtime/action-inspections/REPLACE_WITH_RUN_ID
./cli/automa plugins inspect proposal "$recording" --frame 0
./cli/automa workbench "$recording" --open
```

- **Inspect** reports one step. `--frame N` replays the preceding frames first,
  so a decision at frame N sees its history. Frame numbers start at zero.
  Use `--json` for the structured report.
- **Workbench** lets you step through the images, inspect evidence and try
  different plugins. Use Reset and Start to compare selections from the
  beginning. Playback uses a fixed interval unless you pass `--pace realtime`.
- **Recordings** restore each frame's selections and configuration. An explicit
  plugin or preset overrides the chosen step. Plain image directories use
  filename order and catalog defaults. The recording's `manifest.json` defines
  the inputs. `report.json` contains the inspection results.

Keep the original release archive when replaying a recorded host run. The
recording can refer to code in `runtime/hosts/<host>/bundle/releases/`.
A collection [manifest](docs/reference/cli-simulator-perception-journey.md#upload-to-an-existing-catalog)
passed with `--manifest` lets you try replacement implementations against a
recording using the installed package.

## Operate a vehicle

A **vehicle** is the endpoint you connect to. A **host** is a named controller
installation for that vehicle. A **run** is a session on the host. You can
stop a run, change the controller and run again on the same host.

### Chase simulator

For a new headless simulator, set `AUTOMA_METRICS_UI_DIR` to a Metrics UI
checkout with its packages installed. For a standalone build, follow the
[native simulator guide](simulator/native/README.md#build-and-run) instead.
If Chase is already running, [discover it](docs/reference/cli-simulator-perception-journey.md#primary-journey)
or use its URL directly in `hosts create`.

```sh
export AUTOMA_METRICS_UI_DIR=/path/to/metrics-ui
./cli/automa simulators create
./cli/automa vehicles status
```

Use the URL printed by `simulators create` in place of the example below.
Create the host once, then start a run in **observe-only** mode. This computes
decisions without sending them to the vehicle.

```sh
sim_url=http://127.0.0.1:5051/
./cli/automa hosts create --name chase --provider chase-sim --url "$sim_url"
./cli/automa hosts run --name chase --observe-only
./cli/automa hosts viewer --name chase
```

The viewer pairs the processed frame with its evidence and shows the
decision and application result. Ctrl-C closes the viewer. The run continues
until you stop it. For a terminal view, use `plugins stream`.

```sh
./cli/automa plugins stream --host-name chase --step action --once
./cli/automa hosts status --name chase --long
./cli/automa hosts stop --name chase
```

### Physical PiRacer

The [DonkeyCar deployment guide](deploy/targets/donkeycar/README.md) covers
SSH setup, what gets installed and how to stop the onboard service.
Review the deployment with `--dry-run` before creating a host. Creation
installs the harness and boot service, deploys the release and verifies the
host in manual mode.

```sh
./cli/automa hosts create --name piracer --provider picar --url http://piracer.local:8887 --dry-run
```

After creating the host, use the same run, viewer and stop commands with
`--name piracer`. Start with `--observe-only`.

### Movement and recording

**Omitting `--observe-only` enables movement.** Specify a positive decision
count or explicitly choose `--unbounded`. For example, on the simulator
after stopping the observation run, allow ten decisions and record them.

```sh
./cli/automa hosts run --name chase --num-decisions 10 --record
./cli/automa hosts status --name chase --long
```

A decision count limits completed cycles. Both vehicles keep the newest
waiting capture while a decision runs, so a newer capture can replace one
that has yet to be processed. Use the recording path in the host status
to replay the decisions offline. By default, recordings live under
`runtime/hosts/<host>/bundle/runtime/automation/runs/`.

## Changing plugins

Use `./cli/automa plugins list` to see the packaged defaults and presets.
On a host, distinguish what's available, what's running and what survives
a restart.

| Goal | Command | Effect |
| --- | --- | --- |
| See the host's catalog | `plugins list --host-name chase --long` | Lists packaged and uploaded revisions and marks the armed plugins. |
| Try a plugin | `plugins arm --host-name chase --name action/hold` | Requests a change for the next cycle. Control mode stays the same. |
| Check adoption | `hosts status --name chase --long` | Compares the staged configuration to what the host applied. |
| Keep a packaged selection | `plugins save --host-name chase --step action` | Stages the armed selection for startup. Saving the default follows future catalog defaults. |
| Deploy edited code | `hosts update --name chase --restart` | Packages the current code and restarts the host with saved selections and defaults for unsaved steps. |

Perception, memory and proposal can run several plugins in order. Use
`plugins disarm` to remove one or `plugins arm --preset` to replace a step's
selection with a preset. Observation, plan and action each require one
plugin. To undo the example above, arm `action/selected` and save it again
if you saved `hold`. If a saved plugin leaves the catalog, arm a replacement
on the running host and save the selection before updating.

The host builds changed steps before applying them together between frames.
If construction fails, the previous selection stays active. An executable
change [clears history](autonomy/decision_cycle/restage.py) owned by the
first changed plugin and those after it in execution order. Changing only
action preserves memory. Changing perception can invalidate memory even if
the same memory plugin remains selected.

For experiments outside the checkout, [upload a plugin or collection](docs/reference/cli-simulator-perception-journey.md#upload-to-an-existing-catalog).
Uploading makes a revision available. Arm it to use it. Uploaded plugins
last until the host restarts and cannot be saved as startup selections.
On a PiRacer, `hosts update` ships saved selections to the vehicle.

## Where to go next

- **Build a plugin.** Start with the step guides in [the decision cycle](#how-a-decision-works).
  The [harness](autonomy/decision_cycle/) defines the contracts.
  [Implementations](implementations/decision_cycle/) supply algorithms and
  catalogs. The [CLI](cli/automa_cli/) assembles and operates them.
- **Find command options.** Use `./cli/automa plugins help` for a group and
  `./cli/automa plugins inspect action --help` for a specific command.
- **Clean up Chase.** Stop the run, then use `./cli/automa hosts delete --name chase`.
  To end a simulator you created, run `./cli/automa simulators delete --url "$sim_url"`.
  Host deletion removes local host files, including recordings and release archives.
- **Contribute.** See [testing and validation](tests/README.md#validating-a-change)
  and the [documentation index](docs/README.md). Keep generated state in
  `runtime/` and experiments in `lab/` out of Git.
