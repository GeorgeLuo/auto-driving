# Automa Vehicle Automation Workspace

This repository is the local source of truth for a vehicle-agnostic automation
framework, a PiRacer/DonkeyCar target, and a Chase simulator adapter. Each frame
runs one decision cycle of six steps: perception, observation, memory, proposal,
plan, and action. Every step runs the plugins selected for it in its own
activation (`runtime/<step>/active.json`). The default action plugin, `selected`,
authorizes the plan's selected command. A shared execution runtime owns movement
mode, delivery, freshness, and stopping on both Chase and PiCar. Starting
`hosts run --name <host>` enables autonomous movement;
`--observe-only` runs the same plugins without delivering their output.
`--host-url <host>` runs that existing host instead of starting one, and the host reports its host name.
Without a proposal, the cycle produces idle control.

## Setup

From the repository root, create and activate a local environment, then install
runtime and analysis dependencies:

```sh
python3 -m venv .venv
source .venv/bin/activate
python3 -m pip install -r requirements.txt
```

Activate the existing environment with `source .venv/bin/activate` in each new
terminal. The CLI uses that terminal's `python3`; it is a repository executable,
so no package installation or PATH change is needed. Without activation, use
`.venv/bin/python cli/automa help`.

Use the CLI from the repository root:

```sh
./cli/automa help
./cli/automa vehicles help
./cli/automa simulators help
```

Run the deterministic test suite. GitHub runs this same command. It calls code in-process and does not start another program:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tests/run.py
```

Run the systems suite, the tests that start another program:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tests/run.py --systems
```

Before pushing, run only the tests your change reaches. [`tests/README.md`](tests/README.md#validating-a-change) explains how to choose them with a group and `-k`.

For Python changes, install the development checks and run the same command as CI:

```sh
python3 -m pip install -r requirements-quality.txt
python3 -m scripts.validation.check
```

The command compares your branch, working tree included, with `origin/main` and
fails only on findings the branch introduces, so existing debt needs no baseline.
Ruff checks maintained Python code and tests; basedpyright checks production code
and analysis tooling; import-linter checks the dependency contracts between
`autonomy`, `implementations`, and `cli`. QCA, Vulture, and a related-functions
comparison add review questions about the change, which do not fail the check. Use `--ruff-only` for the fast lint pass while editing. See
[the validation guide](tests/README.md#python-quality-checks) for checking a
commit, whole files, or text, and for the findings file each run can write.

Include the live smoke test against the Chase simulator at `CHASE_UI_WS_URL`, or check a powered-on Pi without moving it. Both commands run the systems suite:

```sh
PYTHONDONTWRITEBYTECODE=1 python3 tests/run.py --live-sim
PYTHONDONTWRITEBYTECODE=1 python3 tests/run.py --live-pi
```

The Pi check reads autonomy status only. It does not send drive or mode changes,
restart the runtime, or connect over SSH. See [`tests/README.md`](tests/README.md)
for prerequisites and endpoint overrides.

## First-Time Navigation

After setup, use this path instead of reading the repository directory by
directory:

1. Run `./cli/automa help` to see what the tool can do, then descend one command
   level at a time with commands such as `./cli/automa vehicles help`. Use
   `--help` only when you reach the final command you intend to run.
2. Choose the [Chase simulator workflow](#chase-simulator-workflow) for local
   development or the [physical PiRacer workflow](#physical-piracer-workflow)
   when deploying to hardware.
3. Read [`tests/README.md`](tests/README.md) before changing behavior. It explains
   test ownership, focused module runs, and the explicit simulator and Pi
   boundaries.
4. Use [`docs/README.md`](docs/README.md) for documentation navigation,
   architecture references, and research notes. Optional change inspection:
   `python3 -m qca`.
5. Treat `runtime/` and `lab/` as generated state. Start from tracked source and
   the CLI rather than using files in those directories as an API.

## Project Layout

- `autonomy/` contains sensor- and environment-agnostic vehicle, perception,
  memory, decision, and runtime contracts plus generic orchestration. It contains no
  perception algorithms.
- `implementations/` contains concrete vehicle adapters, perception plugins,
  and runtime hosts.
- `cli/` contains the `automa` command and its implementation.
- `tests/` holds the in-process `deterministic/` suite that CI runs and the
  local-only `systems/` suite, which starts other programs and holds the
  explicitly opt-in live checks.
- `deploy/targets/donkeycar/` contains the physical harness, pinned DonkeyCar
  source manifest, and local vendor patch.
- `frontend/donkeycar/` contains the optional local DonkeyCar control frontend.
- `runtime/` contains generated controller bundles and process state. It is
  ignored by Git.
- `lab/` contains captures, reports, and experimental artifacts. It is ignored
  by Git.
- `scripts/` contains transitional calibration and inspection tools plus the
  internal DonkeyCar restart helper. User-facing deployment and runtime
  workflows belong in `automa`.

The documentation entrypoint is [`docs/README.md`](docs/README.md). The
canonical directory contract is
[`docs/reference/directory-structure.contract.json`](docs/reference/directory-structure.contract.json).

## CLI Model

The command groups intentionally distinguish different kinds of state:

A host's local browser entrypoint is **Automa**, with links to
**Perception** at `/perception` and **Memory** at `/memory`. `hosts viewer
--name <host>` serves and opens it until interrupted; `hosts still --name <host>`
saves and opens one JPEG of that host's latest processed frame. `plugins stream`
serves the same pages beside its terminal output. A run serves no pages, so ending a
viewer or stream leaves the run going. Perception owns its image buffer, while
`RuntimeViewServer` owns the listener, routes, and shutdown.

| Command | Reads or changes |
|---|---|
| `workbench <source_dir>` | Replays a local image directory or recorded run through the controller steps. `--serve` keeps the workbench available in the runtime viewer; `--open` also opens its page in a browser. |
| `vehicles status` | Shows each simulator that `simulators create` started and `vehicles remove` has not stopped listing, then each vehicle that `vehicles discover` listed, with their reachability, endpoints, and the hosts created at each. `--url` shows only that vehicle, in either URL form. Prints `None listed.` when nothing is listed. Exits 1 when a vehicle is listed and none is reachable, or the `--url` vehicle is not listed. |
| `vehicles discover` | Lists the vehicle given by `--provider` (`chase-sim` or `picar`) and `--url` in `vehicles status` once it can take a host; `--force` lists it regardless. A simulator that `simulators create` started is already listed; after `vehicles remove`, discovering it lists it again without writing a second record. |
| `vehicles remove` | Stops listing the vehicle at `--url`. A simulator that `simulators create` started keeps running until `simulators delete`, and `vehicles discover` lists it again. |
| `hosts viewer` | Serves the runtime viewer (Perception, Memory, Action and Plugins) fed from the host named by `--name`, or at `--host-url` (the URL `hosts status` shows for it), and opens it in the browser until interrupted. Exits 2 when no such host exists, it is not running, or it does not answer. |
| `hosts still` | Saves a JPEG of the latest processed frame from the host named by `--name`, prints its frame id, age and health, and opens it. An idle Chase host has no frame until a run is started. A PiCar with no frame has a camera that is not ready. Exits 2 when no such host exists, it is not running, it does not answer, or it has no frame. |
| `hosts status` | Shows each host's state and whether its simulator lists it. When that simulator does not answer, the attachment line says it is not answering. `--long` adds its deployment and the release `hosts update` last packaged, then each step's staged selection, `saved` when `plugins save` saved it and otherwise the step's `default`, beside the selection the running host applied with its runs, failures and last error, then the run and its view. A step reads `as staged` only when the host runs the staged plugins with their staged configs; restaged configs wait for a restart, so until then status names the plugins whose configs differ. An invalid staged step and an unavailable host are each reported without hiding the other. `--json` carries the same under each host's `run`. With `--name`, exits 1 when that host is missing, stopped, not answering, or reports an error. |
| `plugins list` | Offline: lists the packaged catalog, each step's `implementations/decision_cycle/<step>/catalog.json`, by step, defaults first and marked, then each step's presets and their plugins, its default marked; `--step` filters and `--json` adds each definition's entrypoint, default config and description, and `step_presets`, each preset as its catalog file lists it with `default` marking the step's. With `--host-name` (or a runtime `--url`), lists what that host has armed instead; `--long` lists the host's whole catalog, packaged and uploaded, with its version and the armed plugins marked. A workbench `--url` arms nothing and lists only with `--long`. Exits 2 while the host's last arming failed. See the [simulator prototype flow](docs/reference/cli-simulator-perception-journey.md#arm-on-an-existing-runtime-host). |
| `plugins upload` | With `--host-name` (or a runtime or workbench `--url`), stores `--file` in that existing catalog as `--name <step>/<plugin>` with its `--entrypoint` and optional `--config`, refusing source that does not compile. `--arm` also arms it through the same operation as `plugins arm`. |
| `plugins arm` | With `--host-name` (or a runtime `--url`), loads the plugins named by `--name <step>/<plugin>`, as `plugins list --long` names them, and applies them at the host's next cycle without restarting automation. Repeat `--name` to arm several plugins, across steps, together and in order. On observation, plan and action, which run one plugin, the armed plugin replaces the current one. `--preset <step>/<preset>`, as `plugins list` names it, instead replaces what the step has armed with the preset's plugins, in its order, and the step then reports the preset. The host refuses a preset unless its catalog holds each of those plugins as the preset configures it, so a preset that configures a plugin unlike the catalog, or names a plugin an upload replaced, exits 2. An import or construction error fails the command (exit 2) and keeps the previous selection. |
| `plugins disarm` | With `--host-name` (or a runtime `--url`), deselects the plugins named by `--name <step>/<plugin>`; repeat `--name` to disarm several, across steps, together. `--step <step>` clears perception, memory or proposal, and `--all` clears all three. Observation, plan and action keep their one plugin (arm a replacement instead). A changed selection replaces every step's runner and starts an empty shared-memory map at the next cycle; catalog entries remain available. |
| `plugins save` | With `--host-name`, stages what the running host has armed, in every step or the `--step` given, as the plugins it starts with; it does not change what the host runs now. `hosts update` keeps a saved step, with the catalog's current specs and configs, instead of staging its default, and saving a step's default makes it follow the default again. A Chase host loads the saved plugins each time it starts; a PiCar once `hosts update` ships them. Refuses (exit 2), saving nothing, while the host's last arming has failed, for uploaded plugins, which last until the host restarts, and for plugins its staged release does not package. |
| `plugins stream` | With `--host-name`, polls the `--step` (perception, memory, proposal, plan or action) on a running host, redrawing the terminal as it updates. Perception shows the latest perception from the host's `/host/observation/latest`; memory shows each applied plugin's health and counts; proposal, plan and action print that step's record from the latest cycle the host published, with its age, generation, plugins, and the step's and each plugin's time, and action also shows how the host applied control. A running terminal stream serves the local runtime view: a frame-matched `/perception` page, a `/memory` map whose keys are `record_id`s (click a key to see the retained value), and the action view below. |
| `plugins inspect <step>` | Offline: replays an image, image directory, or recorded run through the whole cycle and reports perception, memory, proposal, plan, or action. Restores recorded selections; `--preset` or `--plugin` overrides the inspected step. `--frame N` reports one frame after replaying its history. `--record` saves `report.json` and copied frames under `runtime/<step>-inspections/`. See [Plugin inspection](#plugin-inspection). |
| `hosts create` | Creates a named host for the vehicle given by `--provider` (`chase-sim` or `picar`) and `--url`, installs its release, and starts it. `vehicles status` names each vehicle's provider and URL. |
| `hosts delete` | Stops the run and host, then removes its local files. PiCar harness files remain onboard. `--force` removes a PiCar's local record when the Pi cannot be stopped. |
| `hosts update` | Packages a versioned release for the vehicle's host and stages each step's `plugins save` selection with it, else the step's default (`plugins list` marks the defaults), replacing whatever else each step had staged: a PiCar receives it over SSH, a simulator vehicle keeps it locally. With `--restart`, the host restarts onto it and verifies every step runs its staged plugins. |
| `hosts run\|stop\|restart\|status` | Starts, stops, restarts or inspects a run on the host. Status includes the vehicle endpoint, host URL and simulator attachment. `stop` ends the run; the host stays attached until `hosts delete`. |
| `simulators create` | Starts a headless Chase simulator from the Metrics UI checkout at `AUTOMA_METRICS_UI_DIR`, with its launcher's default configuration, on the first free port from 5051, and prints its URL. It runs until `simulators delete --url` ends it, which refuses while a host was created at it and removes only the record of one that has exited. `vehicles remove` stops listing it without ending it. |
| `simulators create --backend native` | Starts the standalone [experimental C++ environment](simulator/native/README.md). Equivalence with Metrics UI covers motion and protocol only. Camera and perception equivalence are unverified. Build it first. Use `--config FILE` for a custom map. |
| `simulators status` | Shows each simulator `simulators create` started, whether it answers, its frontend, and the hosts created at it. `--long` adds the launcher location, configuration and log. `--json` prints `automa_simulators_status`. With `--url`, exits 1 when that simulator is missing, exited, or unreachable. |

The runtime viewer's **Plugins** table refreshes every 500 ms. Revision columns
are hidden by default; **Show revisions** reveals them for debugging. **Enabled**
means the plugin is in the host's applied selection; it changes after adoption,
while requested and applied revisions show pending selection changes. A
stopped session can still have enabled plugins. The table reports and
changes selections for all six steps. **Origin** identifies the available entry as packaged or
uploaded, independently of which revision is applied. Uploads add rows or
replace an available revision without editing the packaged catalog files.
Enabled uses green and red dots, with an amber **Unknown** dot when selection
data is unavailable. A polling failure marks the last rows as stale catalog data
until a successful refresh. Messages above the table appear only for errors.
Above the table, the page lays out the six steps left to right in run order,
each listing its applied plugins top to bottom in the order they run. It
refreshes with the table, dims with it on a polling failure, and shows
**Unknown** for a step without selection data.

Upload an external **collection** once, then refer to it by name:

```sh
./cli/automa plugins upload --host-name chase-sim-chaser --manifest /path/to/experiment/manifest.json
# Collection: chase-experiment
# Next: ./cli/automa plugins arm --host-name chase-sim-chaser --collection chase-experiment
./cli/automa plugins list --host-name chase-sim-chaser --long
./cli/automa plugins arm --host-name chase-sim-chaser --collection chase-experiment
```

A starting manifest format is:

```json
{
  "name": "chase-experiment",
  "source_directory": "src",
  "plugins": [
    {
      "name": "proposal/drive_forward",
      "entrypoint": "chase.drive:DriveForward",
      "config": {"throttle": 0.6}
    }
  ]
}
```

`source_directory` is relative to the manifest and defaults to its directory.
Every module under it that Python can import by name is included, and each
entrypoint names one of them; scripts such as `run-sim.py` and folders such as
`.venv` are skipped. Use relative imports between collection modules
and installed imports for framework interfaces (including camera feed types).
Package modules and shared code travel together as one uploaded source revision,
which recordings retain for replay. Upload validates Python syntax without
importing or constructing plugins; those checks happen when armed.

The ordered `plugins` array determines collection membership and arm order.
Arming a collection uses the same add/update semantics as repeating `--name`:
existing plugins remain selected, and observation, plan and action replace their
single plugin. A step whose plugins change no longer reports its preset.
`plugins disarm --collection <name>` takes the collection's plugins back off;
observation, plan and action keep theirs until you arm a replacement. Use
`plugins disarm --all` first when replacing the existing perception, memory and
proposal selections. Collection references resolve to the
catalog's available plugin revisions when armed. Re-uploading alone leaves the
running pipeline unchanged. A collection and its plugins are published together,
or not at all. Collections last with their live catalog, just like uploaded
plugins, and cannot be saved as staged defaults. `--arm` also works with
`--manifest`; `--json` reports the collection name and each registered definition.

Uploaded plugins stay in the host's catalog until that host restarts; `plugins upload`
and `plugins list --long` print the host run beside the catalog version. A
restart onto a new release clears them: `hosts update --restart` on a PiCar,
and on a simulator vehicle the next `hosts run` after a `hosts update`, which
moves an idle host onto the latest release. Upload them again after either.

`plugins arm` and `plugins disarm` change the existing host's selections without
starting or stopping automation or changing control mode. They leave staged
activations unchanged; a host restart restores staged selections. Both take
`--host-name <host>` or `--url <runtime-url>`. Workbench catalogs support upload only.

```sh
./cli/automa plugins arm --host-name chase-sim-chaser --name perception/classical_regions
./cli/automa plugins arm --host-name chase-sim-chaser --preset perception/visual_observer
./cli/automa plugins disarm --host-name chase-sim-chaser --name proposal/avoid_recent_obstruction
./cli/automa plugins disarm --host-name chase-sim-chaser --step memory
./cli/automa plugins disarm --host-name chase-sim-chaser --all
./cli/automa plugins disarm --host-name chase-sim-chaser --name memory/bounded_evidence --name proposal/avoid_recent_obstruction --json
```

Repeated `--name` options disarm as one request; plugins they do not name stay
selected. `--name`, `--step` and `--all` cannot be combined.
An unknown plugin ID fails the whole request; already inactive catalog IDs are
successful no-ops. Disarmed instances follow the existing reset lifecycle,
which can clear their tracking or memory state. Re-arming creates fresh
instances, while plugins that remain selected keep their state.

Human output reports `Disarming: requested`, `applied`, or `failed`, followed by
requested and applied selections and a status command. `--json` returns
`automa_plugin_disarm`, retaining the shared `arming` selection state.
Exit 0 acknowledges the request; the next cycle applies it. Exit 2 reports a
failure. When no session is running, changes remain requested until a cycle
runs; status never presents a pending deselection as applied.

`plugins stream` takes the same flags for every step. By default each
refresh redraws the terminal view and updates the local view whose URL it
shows. `--json` prints one probe per refresh in place of both, for
scripts: `host_perception_live` for perception, `host_memory_live` for
memory, and `host_<step>_stream` for proposal, plan and action, or the
`host_decision_error` that kept the step from a matched cycle. Every probe has
a `status`. `--once` prints one render or probe without a local view and exits
2 unless its `status` is `live`. Any other status
(`stale`, `absent`, `error`, `unavailable`) comes with an `error`,
the text of what went wrong; a `host_decision_error` also names its code in
`error_code`. A `stale` frame, or a cycle that raised before the step recorded,
keeps the frame's fields beside that `error`.
When no runtime host can be addressed, every step emits one `unavailable` JSON
probe and exits 2, even without `--once`; the error names the command that
starts one. Terminal streams show the same probe verdict and reason, and
perception labels the publication's health separately from that verdict.

Every running terminal stream (perception, memory, proposal, plan, action)
also serves a `/decision` page and prints its URL as `action view:`. The page
pairs the host's latest accepted cycle with its frame, the retained evidence its
proposals read, the candidates, the plan's selection, the action's authorized
command and how the host applied it. When no matched cycle can be read, the
line gives the reason, and the `/perception` and `/memory` pages still follow
the observation.

Every vehicle's runtime host serves the same routes; the CLI finds a Chase
host from its host record and a PiCar's from its staged `base_url`.
Perception reads `/host/observation/latest`: a healthy publication with a
perception payload is live, and `age_ms` comes from the host's clock.
Memory reads the retained step in `/host/status`: the step's presence is
live. Its `plugins[]` entries retain each applied plugin's `state` and expose
that plugin's `health`, `epoch_id`, `record_count`, and `bounds` alongside it;
`evidence_publisher` names the plugin whose evidence is published.
`last_error` and counters report the step's update health.
Use the nested perception result and plugin reports to inspect plugin outcomes;
`live` describes availability rather than promising that every plugin succeeded.

`hosts update` requires a host created with `hosts create --name`. Its
configuration record identifies the host and the vehicle endpoint. A directory
or an old activation alone does not create a host. `--dry-run` prints the
deployment plan without writing it.

Every staged step records `metadata.controller_bundle` with `root_dir`,
`autonomy_dir`, `implementations_dir`, `runtime_dir`, and `release`.
`hosts status --long` names the release `hosts update` last packaged.
The paths identify the staged code; `release` identifies the packaged source
and archive. Plugin selections and constructor configs remain in `plugins`,
`plugin_specs`, and `plugin_configs`.

Replay (`workbench` and every step's `inspect` on a recording)
runs each recorded selection on the release its frames name. It extracts that
archive from `runtime/hosts/<host-name>/bundle/releases/` and ignores whatever is
staged now. If the archive is gone, replay exits 2 naming the release and
`hosts update`.

Use `help` at a command-group level and `--help` for final command options:

```sh
./cli/automa hosts help
./cli/automa hosts update --help
```

## Chase Simulator Workflow

A host exists only after `hosts create` writes its `host-configuration.json` record.
Choose any name; every later `--name` refers to that name. Existing directories
without a record can be adopted. The passive path
preserves the operator's simulator session:

```sh
./cli/automa vehicles status
./cli/automa hosts create --name chase-sim-chaser --provider chase-sim --url http://localhost:5050
./cli/automa hosts run --name chase-sim-chaser --observe-only
./cli/automa hosts viewer --name chase-sim-chaser   # Ctrl-C ends the view, not the run
./cli/automa hosts still --name chase-sim-chaser
./cli/automa hosts status --name chase-sim-chaser
./cli/automa hosts stop --name chase-sim-chaser
./cli/automa hosts status --name chase-sim-chaser
```

Creating the host stages every step's default, which `plugins list` marks:
the `lightweight_observer` perception, `recency_ledger` memory,
`obstruction_avoidance` proposal and `most_confident` plan presets, and the
default observation and action plugins. `hosts update` stages them again with
each new release. To run other plugins, arm them on the running host with
`plugins arm`.

`runtime/` survives Git branch changes. A staged step that cannot be read
shows up in `hosts status --long` as an invalid deployment. `hosts update`
replaces every step with its default. Run it, then check again. Every command
that reads staged documents checks them first and prints the same step, path,
reason, and update command:
startup and restart before launching or stopping a worker, and
`plugins stream --step proposal|plan|action` before reporting. `hosts status --long`
also marks the step `unreadable` beside the selection a running host still applies.
An invalid optional step blocks startup;
an absent optional step keeps its built-in or empty behavior.

See the
[Chase simulator-to-perception CLI journey](docs/reference/cli-simulator-perception-journey.md)
for the layer vocabulary, timeout semantics, and exact recovery behavior.

`vehicles status`, `hosts update`, observation-only startup, viewing, and cleanup do
not select a scenario, change playback or control/input state, or apply vehicle
movement.

Compare each step's staged selection with the one the running host applied,
and list the catalog the host can arm:

```sh
./cli/automa hosts status --name chase-sim-chaser --long
./cli/automa plugins list --host-name chase-sim-chaser --long
```

Run the same staged plugins with movement enabled:

```sh
./cli/automa hosts run --name chase-sim-chaser --num-decisions 10
./cli/automa hosts status --name chase-sim-chaser --long
./cli/automa plugins stream --step perception --host-name chase-sim-chaser
./cli/automa plugins stream --step perception --host-name piracer
```

`hosts run` waits until the runtime session is running, or until its worker
finishes the run. It returns a nonzero result when the run stops, errors, never
starts, or records fewer decisions than it completed; a spawned PID alone is not
reported as success. The run serves no pages and
prints the viewing command, `hosts viewer --name <host>`.

While `hosts viewer` or `plugins stream` serves a host's view, `hosts status
--long` reports its loopback URL, with or without a run; with both, it reports
the one that started first. The page polls the
host's latest publication. Camera capture runs independently from perception, so a
slow plugin consumes the newest available frame instead of accumulating a
backlog. The page displays the latest camera frame with the findings perception
completed for it, and reports the elapsed result age. It can independently hide
regions, labels, or finding kinds. Only image-coordinate findings are drawn over
the camera frame; findings in other coordinate systems remain available in the
data panel.

Stop or restart the worker:

```sh
./cli/automa hosts stop --name chase-sim-chaser
./cli/automa hosts restart --name chase-sim-chaser --observe-only
```

Useful run options:

- `--num-decisions N` bounds the number of completed decision cycles and stops
  movement afterward; N must be positive. Movement-enabled `run` and `restart`
  require a count unless `--unbounded` is set. An observation-only run without
  a count runs until stopped.
- `--unbounded` runs until stopped, overriding `--num-decisions` on either
  vehicle and in either mode. For example:
  `./cli/automa hosts run --name chase-sim-chaser --unbounded`.
  The launch command returns after readiness and prints
  `hosts stop`. Ctrl-C in a terminal stream stops that stream,
  not the worker.
- The next capture starts as soon as the previous cycle finishes: the loop is
  not shut down, no decision is in flight, and no frame is pending. There is no
  configured capture interval.
- Each capture goes straight to the decision worker, so no capture waits and none
  is dropped. Drive ticks during an in-flight cycle are not captures, and
  `frames_received` in `/host/status` counts once per capture.
- `--observe-only` applies no decision output on either vehicle. Starting passive observation in Chase preserves its current simulator session.
- `--record` keeps every completed decision and its exact camera image, capture
  time, and applied step configurations. Both vehicles commit these artifacts
  before counting the decision. The host owns its history under
  `runtime/automation/host-runs/`; the CLI exports it under
  `runtime/automation/runs/`. Separate directories keep the local Chase host
  and CLI from writing each other's recordings. PiCar recordings are copied
  from the onboard run in order and drained on completion or stop; later manual observations
  stay outside the recording. A successful recorded run reports matching
  `Decisions recorded` and `Decisions completed` counts.
- `--log` persists worker output to `automation.log`.

After changing perception or shared autonomy code, package a fresh release
before restarting the worker:

```sh
./cli/automa hosts update --name chase-sim-chaser
./cli/automa hosts restart --name chase-sim-chaser --observe-only
```

### Perception Plugins

Packaged perception plugins, their default configs, and named presets are in
`implementations/decision_cycle/perception/catalog.json`. A staged plugin list is
recorded as the preset it equals, else `custom`.

`./cli/automa plugins list --step perception` lists the packaged perception
plugins. `hosts status --long` reports the staged preset and its enabled plugins
beside the ones a running host applied. `hosts update` replaces the staged selection with the
default. A running worker applies a changed plugin list at its next frame and
changed plugin configs when it restarts; a stopped one uses the selection the
next time it starts. `plugins arm` changes a running host's selection at its
next cycle without staging it:

```sh
./cli/automa hosts status --name chase-sim-chaser --long
./cli/automa plugins arm --host-name chase-sim-chaser --name perception/classical_regions
```

`lightweight_observer` is the production-oriented frame and floor-boundary
chain. `visual_observer` is a diagnostic: it adds feature-motion tracks and is
intentionally much slower. Standalone image preprocessing is available through
`scripts/perception/prepare_vlm_image.py`.

### Plugin inspection

`plugins inspect <step>` reports what a selection detects or retains, or the
proposal, plan, or action record it produces. Every inspect runs the whole
cycle, including observation, through the same replay path as the workbench.
It reads no staged host documents and does not control a vehicle.

```sh
./cli/automa plugins inspect perception path/to/frame.jpg --plugin frame --plugin floor_continuity
./cli/automa plugins inspect memory path/to/images --plugin bounded_evidence
./cli/automa plugins inspect proposal path/to/images --frame 2 --json
```

The source can be one image, a directory of images, or a recorded automation or
inspect run. A recording restores every step's executable selection and config,
including restaging at individual frames. `--preset` or repeatable `--plugin`
overrides only the inspected step; without a recorded selection or override,
each step uses its default. The two selection flags are exclusive. Perception,
memory, proposal and plan accept presets; action accepts plugins.

Use `--manifest` with either inspect or workbench to replace the recording's
plugins by step and ID using a collection manifest accepted by `plugins upload`.
The whole replay uses the installed package. Plugins outside the collection
keep their recorded configs and order, and must be available in the installed
catalog. Every plugin in the manifest must appear in the recording. Use the
manifest separately from packaged preset and plugin flags.

```sh
./cli/automa plugins memory inspect path/to/recording --manifest path/to/collection/manifest.json --frame 2 --json
./cli/automa workbench path/to/recording --manifest path/to/collection/manifest.json --pace realtime
```

The replay reports the manifest path, collection name, and replaced plugins.
`inspect --record` keeps the replacement sources with the executed selections.

Camera manifests (`camera_frames`) and inspection reports (`frames`) preserve
their declared frame order, identity and timestamps. Equal millisecond
timestamps are allowed; timestamps cannot go backwards. Without a manifest,
images use filename order, ignoring case, and times 0, 1000, 2000, ... ms;
file mtimes are not capture times. Operation reports preserve before/after
capture order through the same source adapter. Images are validated before
plugins run. Image directories and recordings default to a 512-frame limit;
pass `--max-frames N` for larger sources, as with `workbench`.

The terminal prints the source, every step's selection and each frame's record,
followed by the step's, its plugins' and the cycle's timing. `--json` returns
`<step>_inspect`: `step`, `run_id`, `source_id`, `source` (path, source ID and
frame count), `selections`, `frames` and `run_dir`. Each frame has its position,
ID, index, timestamp, image path, absence reason, `record`, `plugin_report`,
`timing` for every step, and executable `steps` selections.

The `record` contains:

- Perception: status, signals, things and each plugin run's status, counts and error.
- Memory: every plugin's state, including health, records and epoch, and the evidence publisher. The frame also includes its input `observation`.
- Proposal: status and candidates. The frame also includes its input `observation` and `memory`.
- Plan: candidates, selection and command.
- Action: proposed and authorized output and authority.

Absent frames keep their identity, time and `absence_reason`, with a null
`record` for every step. They reset perception's temporal state without invoking
its plugins. Memory receives absence metadata and can age retained evidence.
A completed report exits 0, including plugin failures recorded in its status.
An unreadable source or seed, out-of-range `--frame`, plugin load error, exception
while replaying a frame, or recording failure exits 2.

`--frame N` reports only the source's Nth frame (0-based), after replaying all
frames before it. `--record` writes `report.json`, a replay `manifest.json`, and
copies of the executed images in `frames/` under `runtime/<step>-inspections/<run>/`, and prints the
path after `Recorded:`. It writes no masks, overlays, or other plugin diagnostic
files. With `--frame N --record`, the manifest and images retain frames 0 through
N, including their cycle inputs and selections; the report still shows only N.
Referenced uploaded plugin sources are retained in `plugins/`. Without
`--record`, inspect writes nothing. A recording is a source for
any step and can be moved or used after the original images are removed:

```sh
./cli/automa plugins inspect perception path/to/images --record
./cli/automa plugins inspect action runtime/perception-inspections/<run> --frame 1
```

Start perception, memory, proposal, plan, or action
inspection with `--shared-memory FILE`. The file is a `shared_memory` JSON
document. For example, save this as `seed.json` to continue cardboard object 7:

```json
{
  "schema": "shared_memory",
  "values": {
    "perception.sim_cardboard_permanence.history": {
      "objects": [{
        "object_id": 7,
        "bbox_xyxy_norm": [0.11, 0.0, 0.76, 0.77],
        "seen_frames": 9,
        "missed_frames": 0
      }],
      "next_object_id": 8
    }
  }
}
```

```sh
./cli/automa plugins inspect perception path/to/next-frame.png --preset chase-v1-detect-by-color --shared-memory seed.json --json
```

The `chase-v1-detect-by-color` preset selects `sim_cardboard_obstacle` and then
`sim_cardboard_permanence`. `sim_cardboard_obstacle` detects visible cardboard
regions, including smaller distant boxes, and separates touching silhouettes
when their lower edges have distinct steps. `sim_cardboard_permanence` runs
after it and associates the nearest detection/history pairs within a normalized
center distance of 0.25, using each detection and identity at most once per
frame. Its
`detection_plugin_id` option names the detection plugin it reads, by default
`sim_cardboard_obstacle`.
A match is labeled `known cardboard 007`; a detection
without a match receives a new identity and is labeled `new cardboard`.
The two plugins emit an overlapping detection/identity pair for every current
obstacle. Detection IDs identify this frame's regions; the permanence plugin
owns identities across frames. Remembered
objects stay in shared memory through three missed frames by default, and a
frame with no detection draws no box. Large jumps and expired history start
new identities. This association uses image geometry and cannot establish
physical identity after arbitrary motion or long disappearances.

Each invocation decodes a fresh map. Plugin state keys follow
`<step>.<plugin_id>.<name>`. Records use
`{"$record": "module.path:ClassName", "data": {...}}`. Seed retained evidence
at `memory.bounded_evidence.ledger` with the record spec
`implementations.decision_cycle.memory.shared.evidence_ledger.ledger:EvidenceLedger`;
the bounded evidence entry in the last frame's `record.plugins[].state` from
memory inspection can be pasted as its `data`. The published `memory.evidence`
value is rebuilt from that ledger on every update. Keys no selected plugin reads are silently unused;
tuples decode as lists, so uploaded plugins must accept that representation.

Absent frames reset perception history, and restages reset the affected plugins'
history keys, including seeded history. JSON reports and recorded `report.json`
include the original file path and document under `shared_memory_seed`. This is
provenance: replaying a recording does not reapply its seed. Pass the flag again
to start another invocation from that history.

### Memory Plugins

Packaged memory plugins, their default configs, and named presets are in
`implementations/decision_cycle/memory/catalog.json`. A staged plugin list is
recorded as the preset it equals, else `custom`.

`./cli/automa plugins list --step memory` lists the packaged memory plugins.
`hosts status --long` reports the staged preset and its enabled plugins as it
does perception's, and `plugins stream --step memory` each applied plugin's
health and counts. Memory's contract names the ledger fields the CLI and viewers
project from each plugin's status. The report itself preserves that status, including absent
ledger keys. As with perception, `hosts update` stages the default and
`plugins arm` changes a running host's selection:

```sh
./cli/automa plugins stream --step memory --host-name chase-sim-chaser
./cli/automa plugins disarm --host-name chase-sim-chaser --step memory
./cli/automa plugins arm --host-name chase-sim-chaser --name memory/bounded_evidence
```

`recency_ledger`, the default, keeps a bounded ledger of observation things and
signals with age expiry and oldest-first eviction.

### Proposal Plugins

Packaged proposal plugins, their default configs, and named presets are in
`implementations/decision_cycle/proposal/catalog.json`. Proposal follows
perception and memory: `hosts update` stages its default preset,
`obstruction_avoidance`. Its default business logic is reached through
[`proposal/catalog.json`](implementations/decision_cycle/proposal/catalog.json) and
[`plugins/avoid_recent_obstruction/plugin.py`](implementations/decision_cycle/proposal/plugins/avoid_recent_obstruction/plugin.py).

`./cli/automa plugins list --step proposal` lists the packaged proposal plugins.
`hosts status --long` reports the staged proposal, plan and action plugins and
the decision generation, and beside each step the plugins the running autonomy
engine applied with its run and failure counts, from the runtime host's
`/host/status`. That is the engine's step, not the proposals any view last
rendered; `plugins stream --step proposal` prints the latest cycle's proposals. A worker loads the staged proposals from the controller bundle when
it starts, as it loads memory, and reports them under `proposal` in its state
and `proposal_plugin_report` in each frame. `hosts update` replaces the staged
selection with the default; `plugins arm` changes the host's selection. A
running worker applies a changed plugin list at its next frame and changed
plugin configs when it restarts; a stopped one uses the selection the next time
it starts. Proposals are part of the decision generation: once the worker runs
the new selection it publishes under the restaged generation, and an open
action view follows it. The generation changes after the cycle confirms
which plugins were applied. A plugin load or removal-reset failure keeps the
old applied selection and generation, and publishing is refused while they
differ from the staged decision. After a config restage it publishes no
decision frames until it restarts:

```sh
./cli/automa hosts status --name chase-sim-chaser --long
./cli/automa plugins arm --host-name chase-sim-chaser --name proposal/avoid_recent_obstruction
```

## Decision Playback Workbench

The workbench reads the same recorded frame order and timing. `automa workbench`
starts each step from `--perception-preset` or
`--perception-plugin`, `--memory-preset` or `--memory-plugin`, and
`--proposal-preset` or `--proposal-plugin`, as `plugins inspect` takes them. With no flag, a step uses its default preset: proposal uses
`obstruction_avoidance`. The CLI and page show each step's preset, where it has one,
and ordered plugins. The displayed frame's `timing` carries each step's and
plugin's time, including when seeking back to a cached frame.
The page's catalog lists available plugins; its separate **Run order** shows
execution order. Newly checked plugins run last, and retained plugins keep
their order. Unchecking every plugin disables its plugins.
Recorded dropout positions remain seekable. The page labels perception as
absent and shows the reason while memory can still show retained records.

```sh
./cli/automa workbench path/to/images --perception-preset multi_obstruction --memory-preset recency_ledger --serve
```

`--serve` keeps the viewer available with this replay on its **Workbench** page
at `/workbench/`; `--open` also opens that page in a browser.

`./cli/automa` with no command and every host's viewer have the same **Workbench**
button. It opens an empty workbench with each step's default preset. Enter an
image directory, then press Start. The Automa icon returns to the viewer's home page.

Changing plugins keeps retained definitions and configs, rebuilds changed steps,
and clears state from the first changed plugin onward. Newly enabled plugins use catalog defaults.
Submitting the same ordered selection again does no extra processing.

While playing, selections apply at the next frame boundary without replaying history.
While paused, a change refreshes only the latest frame using the surviving state. Earlier results keep the selection they
were computed with. After seeking backward, use **Return to latest frame** before
editing plugins. **Reset**, then **Start**, replays from the beginning with the selected
plugins. A currently executing plugin finishes before a change takes effect.

For workbench API integrations, the page and its API sit under `/workbench/`
on the viewer. `GET /workbench/api/state` reports schema
`workbench_image_replay_state`. Read `<step>_plugin_catalog` for availability
and default configs, `active_<step>_plugin_ids` for the selected execution order,
and `machine_detail.pipeline.<step>_preset` for the selection's preset name or
`custom`. The pipeline's `<step>_plugin_report.applied_plugin_ids` reports the
plugins that were applied. The displayed frame's `summary.memory_plugins` lists
every applied memory plugin's health, record count, and epoch, and
`summary.memory_evidence_publisher` names the plugin whose evidence the step
published. `cycle.memory` is the complete memory step report, with its
`plugins[]` and `evidence_publisher`. The other cycle records are
`cycle.observation`, `cycle.proposal`, `cycle.plan`, and `cycle.action`;
real perception output and cycle timing are in `perception` and `timing`.
`<step>_plugin_catalog` includes `digest`.

Send `POST /workbench/api/action` with an explicit step for any selection; omitting
`step` is a 400 input error. `active_plugin_ids` is the common request field
and may be empty. Include the current state's `run_id` during playback:

```json
{"action": "select_plugins", "step": "memory", "active_plugin_ids": [], "run_id": "<current run_id>"}
```

## Physical PiRacer Workflow

The default target is `piracer@piracer.local`, with the Donkey server at
`http://piracer.local:8887`.

Create the host once; its name is independent of the Pi's hostname:

```sh
./cli/automa vehicles discover --provider picar --url http://piracer.local:8887
./cli/automa vehicles status
./cli/automa hosts create --name piracer --provider picar --url http://piracer.local:8887
./cli/automa hosts update --name piracer --restart
./cli/automa hosts run --name piracer --observe-only --num-decisions 10
```

Creation syncs the DonkeyCar harness, installs and enables `automa-donkey.service`,
deploys every step's activation, and restarts and verifies the host in manual mode.
Later boots start that service automatically. `hosts update` packages and deploys a
new controller release; add `--restart` to load changed plugin specs or configs.
Use `--dry-run` on create or update to inspect the commands without writing or connecting.

Creation records the SSH target from `--ssh-target`, `PI_HOST`, or the URL hostname
(with user `piracer`), and the home from `--pi-home`, `PI_HOME`, or `/home/piracer`.
Updates and deletion use that recorded connection. If creation fails after syncing,
the Pi keeps the files already transferred.

The handheld controller is disabled by default. Persist its drive arguments at
creation with `--drive-args=--js`, or on a later update:

```sh
./cli/automa hosts update --name piracer --restart --drive-args=--js
```

Pass `--drive-args=` with `--restart` to restore controller-free startup.
`hosts delete --name piracer` stops and disables the service and removes the
local host directory. Harness files stay in `mycar` under the Pi home, and the
command prints that path. The stop gives up when the Pi does not accept SSH.
A failed stop keeps the local record so deletion can be retried; `--force`
removes it and says the service may still be running on the Pi.

### Physical Activation State

Every physical autonomy deployment stages each step's saved plugins
(`plugins save`), else its default, replacing whatever was staged. The defaults
are the `lightweight_observer` perception, `recency_ledger` memory,
`obstruction_avoidance` proposal and `most_confident` plan presets, and the
default observation and action plugins. Every deployed step records the
same release and bundle paths. The Pi loads those activations. The Donkey assembly runs the
shared autonomy cycle independently of `run_pilot`. The drive loop still runs at
`DRIVE_LOOP_HZ` (20 Hz) and submits a detached sample every tick. Each background
decision takes the newest waiting sample; received samples increment
`frames_received` and waiting samples replaced by newer arrivals increment
`frames_dropped`. No backlog builds. A memory halt keeps receiving samples
without accumulating pending work or overload drops. The matched result remains
`/host/observation/latest`. While mode remains `user`, pilot outputs stay
zero and Donkey DriveMode keeps manual input authoritative.

**Deploy split:** autonomy packages ship the controller tree and activation
files (`runtime/<step>/active.json` for each staged step). The code path that
*loads* the steps into the Donkey loop lives in `manage.py` from **core**. After
harness changes, run core then autonomy with `--restart`. Autonomy `--restart`
verification fails if a step was shipped but `/host/status` does not report
it running the staged plugins.

`plugins arm` and `plugins disarm` change the running Pi host's selection, as
on a simulator; a host restart restores the deployed defaults.
`hosts status --name piracer --long` reports the staged steps and the packaged
release without the Pi online.

### Shared Movement Workflow

Once the host is created (and its release deployed, for PiCar), the same commands
control both vehicles. Change only the host name:

```sh
./cli/automa hosts run --name chase-sim-chaser --num-decisions 10
./cli/automa hosts viewer --name chase-sim-chaser
./cli/automa hosts still --name chase-sim-chaser
./cli/automa hosts stop --name chase-sim-chaser
./cli/automa hosts run --name piracer --num-decisions 10
./cli/automa hosts stop --name piracer
```

`hosts restart --name <host>` stops movement, recreates the host, and
starts it with the requested options. `--observe-only` and `--num-decisions`
have the same control semantics on both vehicles. The simulator
acquires WS input automatically; the onboard host acquires its drivetrain
output automatically. A separate mode HTTP request is unnecessary.

Perception presets can differ: for example, `sim_debug` is a diagnostic that
supplies image-based simulator evidence, while `obstruction_observer` supplies
PiCar evidence. Memory,
proposal, plan, and action retain their shared contracts. The existing
`avoid_recent_obstruction` proposal requests throttle `0.60` and steering away
from lateral obstruction evidence; without qualifying evidence it requests idle.
It does not implement target chasing just because the perception preset detects
an evader.

`hosts update` replaces an old staged `hold` action with the default,
`selected`. `hold` remains available as a deliberately idle plugin; a custom action plugin can change the requested
command but cannot bypass runtime movement authority.

Capture status uses only `frames_received` and `frames_dropped` on both vehicles
and the Chase stream. Received frames are distinct captures accepted at
runtime ingress; dropped frames are received captures replaced before processing.
Counters accumulate for the host process; run summaries show deltas. Intentional
halt/stop discards and uncaptured simulator frame-index gaps are excluded.
Automation `run` and `restart` use `--num-decisions` in place of `--frames`.
Run configuration and `hosts status` use `num_decisions` (`null` means
unbounded, explicitly requested with `--unbounded` for movement-enabled runs); host session status
reports `processed_decisions`.

This change updates the physical harness and vendor HTTP API. Install both
layers before using the shared commands on PiCar:

```sh
./cli/automa hosts create --name piracer --provider picar --url http://piracer.local:8887
./cli/automa hosts update --name piracer --restart
```

### Control Ownership and API

`AutonomyCycleHost` runs the six steps, then passes their result to
`ControlExecution`. A `ControlTarget` provides only `acquire`, `write`, and
`release`. `VehicleControlTarget` sends commands to Chase over WebSocket or to
a remote PiCar over HTTP. Onboard, `DonkeyControlTarget` leaves each command
for the drivetrain loop to pull. Vehicle code cannot introduce a second
launch command, partial-autonomy mode, or throttle multiplier.

The local host and `OnboardRuntimeClient` accept the same `RunConfiguration`
through `start(configuration)` and expose `stop()`. The CLI supplies these
operations for either hosting location. Implementers using the vehicle boundary
can use `implementations.vehicle.access.create_vehicle_access(vehicle, timeout_s=...)`
with the discovered vehicle descriptor. `VehicleControlTarget.acquire` asks
the car to prepare its external input.

The shared runtime rejects results from before a mode transition or from an
invalidated in-flight cycle. Commands expire two seconds after their source
frame; a watchdog stops held output when capture or computation stalls. Cycle
errors, bounded-run completion, and shutdown also stop autonomous output.
The timeout is shared infrastructure, not a vehicle-specific CLI flag.

Cycle records distinguish authorized `control` from actual `application`.
`application.applied` means delivery was acknowledged at the receipt's named
command boundary; it does not assert measured physical motion. The action
record's legacy `proposed_applied` field describes plugin authorization only.
Chase's current WS transport supports directional throttle at fixed scenario
speed, so its receipt declares `directional_fixed_speed`; equal throttle values
do not imply equal simulated and physical speed.

## Generated Runtime State

The local controller layout is generated under:

```text
runtime/hosts/<host-name>/
  bundle/
    autonomy/
    implementations/
    releases/
    runtime/
      <step>/active.json   # perception, observation, memory, proposal, plan, action
      automation/
  deploy/
```

The physical target stores versioned releases under
`/home/piracer/mycar/runtime/controller-releases/` and exposes the active
packages through `/home/piracer/mycar/autonomy` and
`/home/piracer/mycar/implementations`.

## Camera and Optional Frontend

The Donkey server exposes:

- `http://piracer.local:8887/drive`
- `http://piracer.local:8887/frame.jpg`
- `http://piracer.local:8887/frame-highres.jpg`
- `http://piracer.local:8887/host/status`
- `http://piracer.local:8887/host/observation/latest`
- `http://piracer.local:8887/host/observation/transaction`

`/frame.jpg` is the live camera feed. The `/host/observation/*`
endpoints publish the exact onboard-processed frame and its matching
findings (in-memory only; no default history or disk writes).
The CLI viewer uses `/host/observation/transaction`, which returns the
publication and its JPEG together so a newer frame cannot split the pair
between requests over Wi-Fi.

Run the optional local DonkeyCar frontend with:

```sh
./frontend/donkeycar/start.sh
```

Then open `http://localhost:8088/`. Chase simulator UI is owned by Metrics UI;
`./cli/automa simulators create` starts a headless one.

## Architecture and Planning

- [`docs/README.md`](docs/README.md) is documentation navigation and the
  reading order.
- [`docs/reference/onboard-autonomy-flow.html`](docs/reference/onboard-autonomy-flow.html) explains
  the onboard perception, decision, and action flow.
- [`docs/reference/donkey-server-functionality.html`](docs/reference/donkey-server-functionality.html)
  describes the physical Donkey server boundary.

Dependency direction is intentional:

```text
autonomy contracts       -> never import implementations
implementations          -> satisfy and compose autonomy contracts
CLI/runtime entrypoints  -> select implementations and execute the cycle
```

Perception follows a feed-injection model. The stable step wraps a
generic `SensorFrame` and runs configured plugins without knowing which
sensor or meaning any plugin uses. Each plugin declares named feed inputs
and returns only structured signals, spatial evidence, and measurements. The
generic runner resolves and caches those inputs, then owns missing-input and
warm-up status, error isolation, timing, source attribution, and text rendering.
The surrounding cycle owns the sensor frame, so perception output does not
duplicate it. Concrete camera decoding
and every meaning-making algorithm live under
`implementations/decision_cycle/perception/`.

## Transitional Research Tools

The scripts below are useful for inspection and calibration but are not part of
the automation runtime or stable API:

- `scripts/perception/`: still processing, feature tracking, scene motion, and
  relative landmark analysis.
- `scripts/calibration/`: PiRacer visual depth and step/turn experiments.

Run a script with `--help` for its current inputs. Keep scene-specific
assumptions in these tools until they have a validated operation contract.

## Current Pi Configuration

The active physical overrides live in
`deploy/targets/donkeycar/app/myconfig.py`:

- steering left/right/center PWM: `470 / 640 / 555`
- throttle forward/stopped/reverse PWM: `-1200 / 0 / 1200`
- camera: `PICAM`, `640x480`, horizontal and vertical flip enabled

Remote recordings, logs, PIDs, generated controller bundles, lab runs, Python
bytecode, and the generated DonkeyCar vendor checkout are excluded from Git.
