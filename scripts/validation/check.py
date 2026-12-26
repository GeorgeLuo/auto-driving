"""Check Python quality for a change, whole files, or text, and report one findings list.

  python3 -m scripts.validation.check                           working tree against origin/main
  python3 -m scripts.validation.check --base main --head HEAD   a pull request
  python3 -m scripts.validation.check --base C~1 --head C       one commit
  python3 -m scripts.validation.check qca cli/automa_cli        whole files
  python3 -m scripts.validation.check --text cli/x.py < x.py    text evaluated as cli/x.py

A change reports findings throughout changed files and findings introduced
elsewhere. Exit status: 0 clean, 1 blocking findings, 2 a required check could
not run.
"""

from __future__ import annotations

import argparse
import json
import sys
import tomllib
from contextlib import AbstractContextManager
from pathlib import Path

from qca import AnalysisError
from qca.evaluation import (
    Context,
    Document,
    Evaluator,
    change_context,
    evaluate,
    files_context,
    record_evaluation,
    text_context,
)
from qca.evaluators import structure
from scripts.validation import acceptance, evaluators, inspection, plugin_state, review, source_rules
from scripts.validation.summary import render_summary

ROOT = Path(__file__).resolve().parents[2]
PATHS = ("autonomy", "cli", "implementations", "deploy", "qca", "scripts/validation", "tests")
# Both sides of a change are judged by the head's tool configuration.
SHARED = ("pyproject.toml", ".basedpyright")
DEFAULT_BASE = "origin/main"


def build_evaluators(*, ruff_only: bool = False) -> list[Evaluator]:
    ruff = Evaluator("ruff", evaluators.ruff, roots=PATHS)
    if ruff_only:
        return [ruff]
    tools = tomllib.loads((ROOT / "pyproject.toml").read_text(encoding="utf-8"))["tool"]
    # QCA and the inspections leave out what Ruff's configuration excludes; type and import checks have their own.
    excluded = tuple(path.removeprefix("./") for path in tools["ruff"]["extend-exclude"])
    projects = frozenset({"files", "change"})  # Text has no project around it to read.
    return [
        ruff,
        Evaluator("basedpyright", evaluators.basedpyright, roots=tuple(tools["basedpyright"]["include"]),
                  forms=projects, reach="project"),
        Evaluator("import-linter", evaluators.import_contracts, roots=tuple(tools["importlinter"]["root_packages"]),
                  forms=projects, reach="project"),
        Evaluator("vocabulary", evaluators.vocabulary),
        Evaluator("object-casts", source_rules.object_casts, roots=PATHS, excluded=excluded),
        Evaluator("plugin-state", plugin_state.retained_state, roots=("implementations",), excluded=excluded),
        Evaluator("qca", structure, roots=PATHS, excluded=excluded, required=False),
        Evaluator("vulture", inspection.unused, roots=PATHS, excluded=excluded, forms=projects, reach="project",
                  required=False),
        Evaluator("related-functions", inspection.related, roots=PATHS, excluded=excluded, forms=projects,
                  reach="project", required=False),
        Evaluator("recovered-types", source_rules.recovered_types, roots=PATHS, excluded=excluded, required=False),
        Evaluator("field-rules", source_rules.field_rules, roots=PATHS, excluded=excluded, required=False),
    ]


def open_context(args: argparse.Namespace) -> AbstractContextManager[Context]:
    if args.text:
        return text_context(args.text, sys.stdin.read(), root=ROOT, shared=SHARED)
    if args.paths:
        return files_context(ROOT, [Path(path).resolve().relative_to(ROOT.resolve()).as_posix() for path in args.paths])
    return change_context(ROOT, args.base or DEFAULT_BASE, args.head, shared=SHARED)


def exit_status(document: Document) -> int:
    if any(record["status"] == "failed" and record["required"] for record in document["evaluations"]):
        return 2
    return int(any(item["status"] == "blocking" for item in document["findings"]))


def _change_checks(context: Context, document: Document) -> None:
    for name, run, required in (
        ("identical-copies", lambda: source_rules.identical_copies(context, PATHS), True),
        ("change-review", lambda: review.change_questions(context), False),
    ):
        with record_evaluation(document, name, required=required) as record:
            found = run()
            record["findings"] = len(found)
            document["findings"].extend(found)


def _acceptance(context: Context, document: Document) -> dict[str, list[int]]:
    shifts = {}
    with record_evaluation(document, "acceptance-changes", required=False) as record:
        reason = acceptance.skip_reason(context)
        if reason:
            record.update(status="skipped", reason=reason)
            return {}
        found, shifts = acceptance.acceptance_changes(context)
        record["findings"] = len(found)
        document["findings"].extend(found)
    return {name: shift.counts() for name, shift in shifts.items()}


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("paths", nargs="*", help="Evaluate these whole files or directories instead of a change.")
    parser.add_argument("--base", help=f"Base of the change; its merge base with the head is used (default: {DEFAULT_BASE}).")
    parser.add_argument("--head", help="Head revision of the change (default: the working tree).")
    parser.add_argument("--text", metavar="NAME", help="Evaluate standard input as the file NAME.")
    parser.add_argument("--ruff-only", action="store_true", help="Run only Ruff, for a fast editing loop.")
    parser.add_argument("--output", type=Path, help="Write findings.json and summary.md to this directory.")
    args = parser.parse_args(argv)
    if sum(map(bool, (args.paths, args.text, args.base or args.head))) > 1:
        parser.error("evaluate one context: paths, --text, or a change (--base/--head)")
    try:
        with open_context(args) as context:
            document = evaluate(context, build_evaluators(ruff_only=args.ruff_only))
            totals, shifts = {}, {}
            if not args.ruff_only:
                _change_checks(context, document)
                with record_evaluation(document, "file-totals", required=False):
                    totals = review.file_totals(context)
                shifts = _acceptance(context, document)
    except (AnalysisError, OSError, ValueError) as exc:
        print(f"Quality check could not start: {exc}", file=sys.stderr)
        return 2
    summary = render_summary(document, totals, shifts)
    print(summary)
    if args.output:
        args.output.mkdir(parents=True, exist_ok=True)
        (args.output / "findings.json").write_text(json.dumps(document, indent=2) + "\n", encoding="utf-8")
        (args.output / "summary.md").write_text(summary + "\n", encoding="utf-8")
    return exit_status(document)


if __name__ == "__main__":
    raise SystemExit(main())
