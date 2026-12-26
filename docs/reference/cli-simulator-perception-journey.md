# Chase Simulator-to-Perception CLI Journey

Connect to an existing Chase session and view Automa's camera and perception
output. The observation-only run preserves the scenario, playback, control
source and input. If you need a simulator, [start a headless one](#headless-simulators)
first.

Use `help` to descend through command groups and `--help` for final command options.

```sh
./cli/automa help
./cli/automa vehicles help
./cli/automa hosts help
./cli/automa hosts run --help
```

## Primary Journey

Run from the repository root after [setup](../../README.md#setup).
The example assumes Metrics UI is running at `http://localhost:5050` with
Chase loaded. For a simulator started by Automa, use the URL it printed
and skip discovery.

```sh
./cli/automa vehicles discover --provider chase-sim --url http://localhost:5050
./cli/automa vehicles status
./cli/automa hosts create --name chase --provider chase-sim --url http://localhost:5050
```

Create the host once. It starts with the defaults marked by `plugins list`.
For subsequent runs, reuse the name. The viewer opens in a browser and
serves its pages until you press Ctrl-C. Leave the run active to try the
[plugin examples](#upload-to-an-existing-catalog).

```sh
./cli/automa hosts run --name chase --observe-only
./cli/automa hosts viewer --name chase
```

Check what the host applied, then stop the run when finished.

```sh
./cli/automa hosts status --name chase --long
./cli/automa hosts stop --name chase
```

`vehicles status` lists managed simulators and discovered vehicles with
their provider, URL and reachability. It prints `None listed.` on a fresh
checkout.

`hosts status` shows each host, its vehicle, attachment, runtime URL and
process ID. `--long` adds the release, staged and applied steps, run and view.
`--name` selects one host.

`hosts viewer --host-url <runtime-url>` also selects a locally registered
host by the runtime URL in its status. The viewer exits 2 if that host is
unknown, stopped or unreachable. When a host answers without a live frame,
the viewer reports the reason. `hosts still --name chase` saves
and opens one JPEG and prints its frame ID, age and health. A newly created
Chase host has no frame until its first run.

## Headless simulators

Start a separate simulator with the default Metrics UI backend. Set
`AUTOMA_METRICS_UI_DIR` to a checkout with its Node packages installed,
including `node_modules/.bin/tsx`.

```sh
export AUTOMA_METRICS_UI_DIR=~/path/to/metrics-ui
./cli/automa simulators create
./cli/automa simulators status --long
```

The CLI runs `scripts/play-chase-headless.mjs` with its default configuration
unless you supply `--config FILE`. To run without Metrics UI, follow the
[native build instructions](../../simulator/native/README.md#build-and-run)
and use `simulators create --backend native`. Both use the `chase-sim` provider.
The native prototype supports the same control protocol. Its camera output
can differ.

Both launchers use the first free port from 5051 through 5099. Use the printed
URL in the [primary journey](#primary-journey). If the launcher exits or
fails to report readiness within 45 seconds, creation exits 2 and prints
the end of `runtime/hosts/simulators/<port>/simulator.log`.

The simulator outlives the command. To remove a test deployment, delete
its host first. This removes local host files, including releases used by
recordings. Substitute the actual simulator URL for the example.

```sh
./cli/automa hosts delete --name chase
./cli/automa simulators delete --url http://127.0.0.1:5051/
```

## Discovery and run lifecycle

`vehicles discover` lists a new vehicle in `runtime/hosts/discovered.json` if
it can take a host. Chase discovery probes passive camera capture. A PiCar's
machine must answer. Otherwise discovery exits 2 unless you use `--force`.
An HTTP(S) origin maps to `/ws/control`. An explicit WS(S) URL keeps its
non-root path.

`vehicles remove --url <url>` stops listing the vehicle. A managed simulator
keeps running, and rediscovering it restores the listing on its existing
record. `simulators delete` refuses to stop a simulator while any host uses it.

`runtime/` survives branch changes. `hosts update --name chase`
packages a release and stages each step's saved plugins with the catalog's
current specs and configs. Other steps get their defaults. Check
`hosts status --long` for unreadable steps before startup. Add `--restart`
to the update to restart an existing host onto that release. Otherwise the
next named run moves an idle Chase host onto a newer release.

`hosts run --observe-only` returns once the session is running or has
completed successfully. The run serves no pages. Closing a viewer or terminal
stream leaves the run active. `hosts stop` ends the run and leaves the host,
its catalog and any separate viewer available.

A movement-enabled run needs a positive `--num-decisions N` or an explicit
`--unbounded`. Observation without a count continues until stopped.
`--unbounded` overrides a positive count in either mode. To restart the host
and start a fresh passive run, keep `--observe-only` explicit.

```sh
./cli/automa hosts restart --name chase --observe-only
```

## Upload to an Existing Catalog

Upload a local file to the running host. This example expects
`./prototype.py` to define the perception plugin `Prototype` with
`plugin_id = "prototype"`.

```sh
./cli/automa plugins upload \
  --host-name chase \
  --file ./prototype.py \
  --name perception/prototype \
  --entrypoint prototype:Prototype

./cli/automa plugins list --host-name chase --step perception --long
```

Upload checks syntax and stores a revision. Arming imports the code, resolves
dependencies and constructs the plugin. Use `--config` with a JSON object to
store constructor settings or `--json` for the full receipt.

- `plugins list` shows the packaged plugins and presets offline.
- `plugins list --host-name chase` shows the requested selection.
  Add `--long` for the available catalog, revisions and host run ID. Use
  `--step perception` to filter.
- For a workbench catalog, replace `--host-name chase` with
  `--url <viewer-url>/workbench` on upload or listing. Listing requires
  `--long`. Use the workbench page to select plugins.

For plugins that share local modules, upload a collection. This
`experiment/manifest.json` expects `experiment/src/chase/detect.py` to
define `Detector` with `plugin_id = "detector"`.

```json
{
  "name": "chase-experiment",
  "source_directory": "src",
  "plugins": [
    {"name": "perception/detector", "entrypoint": "chase.detect:Detector"}
  ]
}
```

`source_directory` defaults to the manifest's directory. All importable
Python modules under it travel together as one revision. Use relative
imports within the collection and installed imports for framework interfaces.
Each entry can include a `config` object. The host registers the collection
and its plugins together. Arm them in manifest order by collection name.

```sh
./cli/automa plugins upload --host-name chase --manifest experiment/manifest.json
./cli/automa plugins arm --host-name chase --collection chase-experiment
```

Re-uploading makes a revision available without changing the running one.
Arm again to use the new revision. Uploads survive `hosts stop` but expire
when the host process restarts. A recorded run retains uploaded source for
replay.

For [offline replay](../../README.md#replay-and-compare), pass the same
`--manifest` to `plugins inspect` or `workbench` to replace recorded plugins
by step and ID. Every entry must match a plugin in the recording. Other
plugins keep their recorded configs and order and must be available in the
installed package. Omit preset and plugin overrides when using a manifest.

## Arm on an Existing Runtime Host

For the single-file example, request the available revision and check the latest
processed frame while the run is active.

```sh
./cli/automa plugins arm --host-name chase --name perception/prototype
./cli/automa plugins list --host-name chase --step perception
./cli/automa plugins stream --step perception --host-name chase --once
```

The host constructs changed steps before answering. A successful request
can remain pending until the next cycle. Check the viewer's **Plugins** page
or `hosts status --long` to see what was applied. A one-shot stream checks
the latest publication and exits 2 unless it is live.

An import or construction error exits 2 and keeps the prior selection.
`plugins list` reports the arming error and exits 2 until a successful
selection request clears it. Add `--arm` to an upload for both operations.
The upload stays available if arming fails.

To change several steps at the same cycle boundary, register each plugin
first and repeat `--name` in one command.

```sh
./cli/automa plugins arm --host-name chase \
  --name perception/prototype --name memory/prototype-memory --name proposal/prototype-proposal
./cli/automa plugins list --host-name chase
```

New IDs append in request order. Existing IDs replace their definitions.
Observation, plan and action each run one plugin, so arming one replaces
the previous choice. Disarm with `--name` or `--collection`, or clear a
multi-plugin step with `--step`.

Arming and disarming leave run mode and staging unchanged. The host rebuilds
only changed steps and clears shared state from the first changed executable
plugin onward, including affected step publications. Re-arming an unchanged
definition preserves its history. An idle Chase host adopts pending changes
at the next cycle.

Only packaged plugins can be saved for future starts. If any selected step
includes an uploaded plugin, save other steps individually with
`plugins save --host-name chase --step <step>`. See
[changing plugins](../../README.md#changing-plugins) for presets and startup
selections.

## State Vocabulary

Use these checks to distinguish a running simulator from a live decision cycle.

| Check | What to look for |
| --- | --- |
| `simulators status --long` | Managed simulator process, launcher, configuration and log |
| `vehicles status --json` | `automa_vehicles_status` lists each vehicle, its URL and its hosts. Simulator entries include frontend and game. |
| `hosts status --json` | `automa_hosts_status` lists host URLs, attachment and `run` details. If the simulator's agent list cannot be read, `simulator` is `not answering`. |
| `plugins stream --host-name chase --step perception --once --json` | Latest perception publication and its health |

A running server can have a disconnected frontend. On a native simulator,
`frontend connected` means the compatible endpoint is available without a browser.

An absent or malformed evaluator reference does not block camera perception.
It is excluded from perception, observation, memory, and decision inputs.
Reference-dependent scoring remains unavailable until a valid reference is
present.

Passive discovery requires an atomic `passiveObservation` receipt. Automa
checks session fingerprints and camera identity. A run also requires the
[Chase camera stream](../../implementations/runtime/chase_sim/README.md)
with its own preservation proof. An atomic read alone cannot supply the run.

## Timeout Semantics

`vehicles status`, `simulators status` and `hosts status` take `--timeout-s N`.
Each command shares a five-second default budget across its parallel probes.
`hosts run` and `hosts restart` use that option for runtime readiness.
`vehicles discover` and `hosts create` use a fixed five-second Chase probe.
The separate 45-second simulator launch deadline applies only to creation
of a managed simulator.

## Recovery

| Condition | Recovery |
| --- | --- |
| Server unreachable | Check the URL or [start a headless simulator](#headless-simulators) and use its new URL. |
| Metrics UI frontend disconnected | Open or reload the Metrics UI page, then retry. |
| Wrong game | Select Chase yourself or start a separate simulator. |
| Capture identity or image invalid | Inspect the field named by `capture_identity_invalid` or `capture_image_invalid`. |
| Missing preservation receipt or stream support | Update the simulator to support the required capture protocol. |
| Host missing | Run `hosts create` once for the chosen provider and URL. |
| Deployment missing or staged step invalid | Run the suggested `hosts update` and check `hosts status --long` again. An unreadable step reverts to its default. Valid saved steps survive. |
| Saved plugin missing from the catalog | Change the affected selection on the running host and save it again before retrying the update. |
| Run stopped | Start a fresh observation-only run. |
| View unavailable | Check host status and start `hosts viewer --name chase`. |

`vehicles status` exits 1 when vehicles are listed and none is reachable,
or when the requested `--url` is missing. An empty unfiltered list exits 0.
`hosts status --name <host>` exits 1 for a missing, stopped, unreachable or
errored host. Invalid arguments exit 2.
