# Test Suite

From the repository root, install the test dependencies and run the
deterministic suite. CI runs this suite with coverage and checks
[Python quality](#python-quality-checks) separately.

```sh
python3 -m pip install -r requirements-test.txt
PYTHONDONTWRITEBYTECODE=1 python3 tests/run.py
```

The default suite runs in one process. It fails a test that starts a program.
It needs neither a simulator nor a Pi.

## Validating a change

1. Run a focused test while editing, for example
   `python3 tests/run.py -k decision_cycle`.
2. Run the systems tests that exercise the changed behavior. CI skips this
   suite. Choose the group and filter below.
3. Before pushing, run the full deterministic suite once. For Python changes,
   run `python3 -m scripts.validation.check`, fix blocking findings, and
   review the questions for the final revision.
4. List commands and results under Validation in the pull request. For Python
   changes and reviews, report each material question's location and how you
   resolved it, as described in [engineer guidance](../docs/guidance/roles/engineer.md).

For either suite, `-k` matches a substring of `module.Class.method`, or a glob
if the pattern contains `*`. Repeat `-k` to include more matches. An empty
selection fails. The runner shows the ten slowest tests including setup and
cleanup. Use `--durations 25` to show more or `--durations 0` to hide timings.

### Choose systems tests

Install Chromium with `python3 -m playwright install chromium` before running
browser journeys. The `frontend` group uses Node.js and skips tests when Node
is missing. Run one or more groups, or use `--systems` alone for all groups.
Live checks stay skipped by default.

```sh
python3 tests/run.py --systems journeys -k test_catalog_view -k test_workbench_view
python3 tests/run.py --systems journeys frontend
```

| Change touches | Arguments for `python3 tests/run.py` |
| --- | --- |
| An `automa` command | Select its journeys and use `--systems commands -k commands.<family>` for `automation`, `help`, or `simulators` |
| Plugin upload, arming, disarming, or catalog | `--systems journeys -k journeys.plugins` |
| Automation runs, streams, recordings, or replay | `--systems journeys -k automation_pipeline` |
| Chase runtime host | `--systems journeys -k runtime_host` |
| Viewer or workbench page scripts | `--systems frontend` plus relevant Chromium journeys from the next row |
| Browser interaction | `--systems journeys` with `-k test_catalog_view`, `-k test_upload`, or `-k test_workbench_view` |
| Deployment, release bundle, or imports | `--systems packaging` |
| Quality command | `--systems packaging -k test_quality` |
| QCA | `--systems qca` or `--systems qca -k test_evaluation` for `qca/evaluation.py` |

Find command callers with `git grep -l '"disarm"' -- tests/systems` and
filter by module. Run a whole group when most tests share the changed code,
such as `commands` for `cli/automa` or `journeys` for the runtime host loop.
Changes to the runner or shared fixtures need each group that uses them.

Rerun passing checks only when the code they cover changes, including after
merging `main`. For a failure outside the change, rerun it alone with `-k`
and on `main`, then report both results.

## Python quality checks

The test dependencies include the quality tools. For checks alone, install
`requirements-quality.txt`. The default command compares the branch and
working tree, including untracked, unignored files, with the merge base of
`HEAD` and `origin/main`.

```sh
python3 -m scripts.validation.check
python3 -m scripts.validation.check --base origin/main --head HEAD  # committed branch
python3 -m scripts.validation.check --base HEAD~1 --head HEAD       # latest commit
python3 -m scripts.validation.check autonomy/runtime/client.py      # whole file
python3 -m scripts.validation.check --text cli/draft.py < draft.py  # standard input
```

Changes report findings throughout changed files. Project-wide checks can also
find new problems elsewhere, such as a broken caller. Only introduced findings
can block a change. Whole files, directories, and text have no comparison
baseline, so existing problems can block too. Text skips project-wide checks.
Use `--ruff-only` for fast feedback while editing.

**Exit codes** are `0` for no blockers, `1` for blocking findings, and `2` for
a startup or required-check failure. Review checks can fail without changing
the exit code. Inspect the check results and report any missing review.

The terminal and Markdown summary show up to 50 findings per status. Use
`--output DIR` to save `summary.md` and the complete
[`findings.json`](../qca/README.md#findings-for-any-context). CI publishes
the summary and keeps both files in the `quality-findings` artifact on pull
requests and pushes to `main`.

### Blocking findings

- Ruff lints the maintained Python paths, including systems tests.
  basedpyright checks selected type rules. Import Linter enforces package
  boundaries and prevents plugin import cycles. See [pyproject.toml](../pyproject.toml)
  for paths and rules and [check.py](../scripts/validation/check.py) for scope.
- [Source rules](../scripts/validation/source_rules.py) reject
  `cast(object, ...)` and verbatim function bodies copied across production
  modules. The copy check counts at least three statements, including nested
  statements and excluding the docstring. Share the implementation or explain
  necessary independence on the definition with
  `# quality: allow-identical-body -- reason`.
- [Plugin state](../scripts/validation/plugin_state.py) checks step and status
  methods and their helpers for writes to instance or global state. Keep
  history in shared memory. Check an external collection with
  `python3 -m scripts.validation.plugin_state DIR`.
- [Retired vocabulary](../scripts/validation/evaluators.py) applies to text
  files outside `docs/deprecated/`, including documentation.

### Review questions

- [QCA](../qca/README.md) flags approximate clones, repeated branches, complex
  callables, opaque conditions, redundant `any()` guards, swallowed exceptions,
  and tests that may miss behavior. Check the cited sites before consolidating.
- [Vulture and related functions](../scripts/validation/inspection.py) help
  identify unused names and nearby functions that share calls. Check dynamic
  uses before deleting code. Vulture matches spellings and includes plugin
  catalog references. Related functions can suggest edits needed elsewhere.
- Field and type checks ask where values lose their types or bypass
  [shared field validation](../autonomy/fields.py). Register document samples
  in [test_documents.py](deterministic/autonomy/test_documents.py).
  For production Python changes, both revisions parse and write back the
  head's samples and mutations. Describe newly accepted, rejected, or
  differently written inputs in the PR. The summary also counts changes in
  rejection error class.
- Check state ownership when lifecycle code changes. When a complexity
  finding disappears and new functions appear, inspect the original
  definition at the **base** location. Per-file totals compare complexity
  and calls to `isinstance` and `issubclass`.

## Where a test goes

Use `deterministic/` beside the package under test, or
`deterministic/integration/` for in-process behavior spanning packages.
Arrange fixtures in-process whenever possible. Use `systems/` when the
behavior requires another program, in the [group it exercises](#choose-systems-tests).

For CLI tests, [`invoke_automa`](shared/cli/invoke.py) returns the command's
exit code and output in-process. It reuses imported modules. Use
[`run_automa`](support/cli_runner.py) for the executable, a fresh import, or
a command that needs its own process, such as `hosts run`. A systems test
can still use `invoke_automa` for its other commands.

Name the regression and assert observable behavior across realistic state
transitions. Define a small plugin fixture when testing the framework.
Packaged plugins evolve independently. Avoid assertions on frontend source,
help paragraphs, or process artifacts. Split large modules by behavior, aim
below 700 lines, and include `__init__.py` in test directories for discovery.

## Support Contract

Keep local fixtures beside their tests and put fixtures used by both suites
under `shared/`. Use `support/` for command execution, disposable documents,
fakes, and network isolation. Tests own their expected outcomes and domain
logic. Copy only needed manifests and sources into temporary directories.
Keep model caches, virtual environments, and recorded runs out of fixtures.

`run_automa` has a 30-second deadline. Outside live runs, both CLI helpers
[restrict address resolution](support/offline/sitecustomize.py) to local
fixtures and reject ports 5050 and 8887. Bind fixture servers to ephemeral
ports.

## Live Simulator Boundary

Start Chase first. The smoke test uses `CHASE_UI_WS_URL` (default
`ws://localhost:5050/ws/control`) and runs a bounded, observe-only host.
Use `--systems live` to limit either live run to the live group. Omitting
that selector runs the full systems suite with the requested check enabled.

```sh
python3 tests/run.py --systems live --live-sim
```

## Live Pi Boundary

The Pi must be reachable at `PIRACER_BASE_URL` (default
`http://piracer.local:8887`) with `automa-donkey.service` running, an action
step loaded, and the runtime in `manual` mode. Override the URL or the
per-request timeout if needed.

```sh
python3 tests/run.py --systems live --live-pi
python3 tests/run.py --systems live --live-pi --picar-url http://192.168.8.120:8887 --pi-timeout-s 3
```

The Pi check only reads `/host/status`. It never sends drive or mode changes,
restarts the runtime, uses SSH, or captures frames. An unreachable or unsafe
endpoint reports `unavailable` and exits 2 before the suite starts.
