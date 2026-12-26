"""Change-level review questions and report-only per-file totals."""

from __future__ import annotations

import ast
import tomllib
from collections import Counter
from pathlib import Path

from qca.analyzer import python_callables
from qca.evaluation import Context, Finding, definitions, finding, in_scope, location
from qca.evaluators import complexity_findings
from scripts.validation.sources import parse

LIFETIME_QUESTION = (
    "This change touches state that outlives a call, survives replacement, or is written outside the owning call. "
    "Which value is authoritative, which transitions change, and which test drives each through its real callers?"
)
EXTRACTION_QUESTION = "What does each new function own, and what can its callers stop deciding?"
COLUMNS = ("Complexity", "Runtime type checks")


def file_totals(context: Context) -> dict[str, list[tuple[int, int]]]:
    """Compare each metric with zero on the missing side of an addition or deletion."""

    before = _counts(context.base, context.paths) if context.base else {}
    after = _counts(context.head, context.paths)
    return {path: list(zip(before.get(path, (0, 0)), after.get(path, (0, 0)), strict=True))
            for path in before.keys() | after.keys()}


def _counts(tree: Path, paths: tuple[str, ...]) -> dict[str, tuple[int, int]]:
    sources = {path: (tree / path).read_text() for path in paths if path.endswith(".py") and (tree / path).is_file()}
    complexity = Counter()
    for item in python_callables(sources):
        complexity[item.path] += item.cyclomatic_complexity
    return {path: (complexity[path], _runtime_type_checks(parse(source))) for path, source in sources.items()}


def _runtime_type_checks(module: ast.Module) -> int:
    names = (node.func for node in ast.walk(module) if isinstance(node, ast.Call) and isinstance(node.func, ast.Name))
    return sum(name.id in {"isinstance", "issubclass"} for name in names)


def change_questions(context: Context) -> list[Finding]:
    if context.base is None:
        return []
    tools = tomllib.loads((context.head / "pyproject.toml").read_text())["tool"]
    lifetime = tuple(tools.get("validation", {}).get("lifecycle_paths", []))
    found = [finding("review", "state-lifetime", location(path, 1), LIFETIME_QUESTION,
                     evidence={"introduced": True})
             for path in context.paths if in_scope(path, lifetime)]
    for path in context.paths:
        if path.endswith(".py") and (context.head / path).is_file() and (context.base / path).is_file():
            found.extend(_extraction(path, (context.base / path).read_text(), (context.head / path).read_text()))
    return found


def _extraction(path: str, base: str, head: str) -> list[Finding]:
    old = complexity_findings(python_callables({path: base}))
    if not old:
        return []
    previous = {name for _, name in definitions(parse(base))}
    added = [name for node, name in definitions(parse(head))
             if name not in previous and not isinstance(node, ast.ClassDef)]
    if not added:
        return []
    remaining = {(item["location"].get("symbol"), item["rule"])
                 for item in complexity_findings(python_callables({path: head}))}
    return [finding("review", "complexity-extraction", item["location"], EXTRACTION_QUESTION,
                    evidence={"introduced": True, "new_functions": added})
            for item in old if (item["location"].get("symbol"), item["rule"]) not in remaining]
