# Quantitative change analysis

Use QCA to find code worth inspecting in a tree or between two Git revisions.
It uses the Python standard library. The repository's
[Python quality check](../tests/README.md#python-quality-checks) runs a subset
of QCA on pull requests. QCA findings are advisory.

## Run a report

Run these examples from the repository root.

```sh
python3 -m qca analyze qca/analyzer.py
python3 -m qca analyze qca tests/deterministic/qca --python
python3 -m qca analyze --ref HEAD qca tests/deterministic/qca
python3 -m qca diff --base origin/main --head HEAD --python qca tests/deterministic/qca
```

Both commands accept files and directories and default to `.` when no paths
are given. `analyze` reads the working tree without requiring Git unless you
specify `--ref`. `diff` compares the two named revisions directly. To inspect
only branch changes since divergence, pass `"$(git merge-base origin/main HEAD)"`
as the base. A rename counts as a deletion and an addition.

Both commands print Markdown. Use `--markdown report.md` to save it,
`--json report.json` for the full machine-readable record, or
`--html report.html` to explore source evidence. You can also render saved
data with `python3 -m qca render report.json --html report.html`.

### Choose the scope

- Multiple paths share a common parent. Include the code and its tests
  together to preserve directory names and resolve private production imports.
- `--python` restricts the inventory to `.py` and `.pyi`. Otherwise, application
  HTML and CSS count toward file and churn totals. Structural metrics use
  Python only.
- Repeat `--include-root` or `--exclude` to narrow core measurements while
  keeping other files in the inventory. Paths are relative to the analysis
  scope. At the repository root, `runtime/` contains generated artifacts and
  `autonomy/runtime/` counts as source.
- The [test classifier](indicators/source_classification.py) recognizes
  `test/`, `tests/`, and `spec/`. Elsewhere, a test-like filename needs a
  top-level assertion, a pytest or unittest import, or a `test_` function.
  Unparseable files with test-like names remain visible as tests.

## Read a report

Start with `review_targets` in a diff, then inspect the relevant `factors`.
Each factor reports measurements, findings, and limitations. Diff findings
cover changed files, including existing issues. Totals, `base_metrics`, and
`delta` cover the configured scope. For comparable results, use one analyzer
version and configuration for both revisions.

| Factor | What to inspect |
| --- | --- |
| [redundancy](indicators/redundancy.py) | Identical multi-statement branches and structurally similar callables. Check `identifier_usage` before sharing code. Normalization can equate `a + b` with `x + x`. |
| [patterns](indicators/patterns.py) | Exception handling, opaque conditionals, and guards like `bool(xs) and any(xs)`. Check custom truthiness and iteration before removing a guard. |
| [functional_style](indicators/functional_style.py) | Mutable defaults, mutating calls, attribute writes, `global`, `nonlocal`, and `open()`. An empty result cannot establish purity. |
| [functionality](indicators/functionality.py) | Stubs and statements after a return or raise in the same body. The scan recognizes explicit protocol and abstract declarations in module-level classes. |
| [coupling](indicators/coupling.py) | Import edges, fan-in, fan-out, and cycles. Check `resolution_details` for parent-module fallbacks. Cycles list strongly connected members in no implied traversal order. |
| [contracts](indicators/contracts.py) | Public signatures, literal return keys, and CLI declarations. Check behavior with real callers. |
| [test_effectiveness](indicators/test_effectiveness.py) | Literal comparisons, repeated operands, assignment readbacks, formatted output, and tests coupled to private production code. |
| [lifecycle](indicators/lifecycle.py) | Recognized lifecycle sites. Check `sites_are_complete` before relying on the list and use runtime evidence to verify cleanup. |
| `end_to_end`, `ui_behavior` | Caller-supplied execution and browser evidence. Both default to `not_measured`. |

[Opaque conditional findings](indicators/opaque_conditionals.py) flag more
than two predicates, repeated subjects, mixed `and`/`or`, or effects such as
a mutating call. One expression can have several reasons. A chained comparison
counts once per comparison. A two-part safety guard like
`x is not None and x.ready` is exempt only from the repeated-subject rule.

An assignment readback such as `value = 3` followed by `assert value == 3`
asks what behavior the test exercised. Tracking covers scalar literals assigned
to local names or direct attributes in straight-line test code. Calls and
control flow stop tracking. An attribute readback may exercise a real setter
or getter.

### Evidence

Static findings carry an `indicator` ID and version. In `evidence`, inspect
`primary` for the exact source range, `related` for other sites, and
`pattern`, `uncertainty`, and `inspection_question` for interpretation.
Graph-wide findings explain a null primary in `primary_reason`. The
`revision` is a Git SHA when available and null for working-tree or in-memory
analysis.

Use `diff --evidence evidence.json` to attach a
[`qca/verification/v1` record](factors/verification.py) for the exact base and
head SHAs. The four verification factors are `test_effectiveness`, `lifecycle`,
`end_to_end`, and `ui_behavior`. Supply command results or expected and actual
values for `passed` or `failed`, and a reason for explicit `not_measured`.
Omitted entries count as unmeasured. QCA validates the record without running
the commands or authenticating their provenance.

## Findings for any context

The quality command uses [`qca.evaluation`](evaluation.py) to combine findings
from multiple tools. Each evaluator receives a directory and paths to inspect.

| Context | Input |
| --- | --- |
| `text_context` | Text evaluated as a named file |
| `files_context` | Whole files or directories expanded to tracked and unignored files |
| `change_context` | A merge base compared with a committed head or the working tree |

An evaluator's `forms`, `roots`, and `excluded` paths determine its scope.
Evaluators with `reach="project"` read their full roots for supported contexts.
They report requested files and, for a change, new findings elsewhere.

Change comparisons match findings by tool, rule, file, enclosing symbol, and
source text, so line shifts alone have no effect. Findings on a named definition
match by question instead of body text. A measured finding can match one
unused base occurrence of equal or greater value. Existing findings become
`review` questions. Only new findings can retain `blocking` status.

`evaluate` returns a `qca/findings/v1` document with the `context`, an
`evaluations` entry per tool (`completed`, `skipped`, or `failed`), and a flat
`findings` list. Each finding has the following fields.

| Field | Meaning |
| --- | --- |
| `tool`, `rule` | Check and rule that reported it |
| `status` | `blocking` or `review` |
| `location` | `path`, 1-based `line` and `end_line`, and optional `symbol` |
| `related` | Other locations involved |
| `question` | What the reviewer should decide |
| `measure` | Numeric `value` and `limit`, or null |
| `evidence` | Tool-specific details, including `introduced` for comparisons |

[`qca.evaluators.structure`](evaluators.py) selects opaque conditionals,
redundant `any()` guards, swallowed exceptions, clones, repeated branches,
and selected test findings. It omits plain string equality. It also reports
callables exceeding complexity, logical line, or nesting limits.

To test a detector independently, use its predicate or call `analyze(context)`
with an [`AnalysisContext`](indicators/context.py). Structure and coupling
share parsed trees. Verification also reads stubs and validates type comments.
[`INDICATOR_REGISTRY`](indicators/__init__.py) lists the shipped detectors.
