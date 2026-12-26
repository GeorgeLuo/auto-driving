"""Independent control-flow and error-handling pattern indicators."""

from __future__ import annotations

import ast
from collections import Counter
from collections.abc import Iterator

from .context import AnalysisContext
from . import opaque_conditionals
from .evidence import LocatedNode
from .report import kind_finding, measured_factor, source_code


FACTOR = "patterns"
INDICATOR_ID = "structure.patterns"
INDICATOR_VERSION = "1"
# Each detector supplies a report message and a question for the reviewer.
PATTERNS = {
    "bare_except": (
        "Bare except clause observed.",
        "Inspect whether catching every exception is intentional at this boundary.",
    ),
    "broad_except": (
        "Broad except for Exception or BaseException observed.",
        "Inspect whether this broad exception boundary is intentional.",
    ),
    "raise": (
        "Raise statement observed.",
        "Inspect whether this raise is part of the intended boundary contract.",
    ),
    "logged_error": (
        "Recognized error-logging call observed.",
        "Inspect whether this error log preserves the owning boundary's recovery contract.",
    ),
    "swallowed_exception": (
        "Except body is only pass; exception may be swallowed.",
        "Inspect whether swallowing this exception is intentional and observable.",
    ),
    "redundant_any_guard": (
        "bool(container) guards any() over the same container. "
        "For ordinary containers any() already handles emptiness; "
        "inspect builtin shadowing and custom truth/iteration effects before simplifying.",
        "Inspect builtin shadowing and custom truth or iteration effects before simplifying.",
    ),
}
DETECTOR_IDS = {kind: f"{INDICATOR_ID}.{kind}" for kind in PATTERNS}


def analyze(context: AnalysisContext) -> dict[str, object]:
    """Measure recognized error and control-flow patterns."""

    findings = [
        item
        for path, tree in context.trees().items()
        for node in ast.walk(tree)
        for item in _findings(context, path, node)
    ]
    counts = Counter(item["kind"] for item in findings)
    metrics = {f"{kind}_count": counts[kind] for kind in PATTERNS}
    opaque = opaque_conditionals.analyze(context)
    return measured_factor(
        {**metrics, **opaque["metrics"]},
        findings + opaque["findings"],
        [
            "Inspect intent at the owning boundary; recognized patterns are not a style grade.",
            "Redundant-any guards match syntax only: builtin bool/any and ordinary container semantics are not proven. Aliases, attribute guards, and arbitrary iterator factories are not followed.",
            *opaque["limitations"],
        ],
    )


def _findings(context: AnalysisContext, path: str, node: ast.AST) -> Iterator[dict]:
    if isinstance(node, ast.Raise):
        yield _finding(context, path, node, "raise")
    elif isinstance(node, ast.Call) and is_logged_error(node):
        yield _finding(context, path, node, "logged_error")
    elif isinstance(node, ast.ExceptHandler):
        if node.type is None:
            yield _finding(context, path, node, "bare_except")
        elif is_broad_except(node.type):
            yield _finding(context, path, node, "broad_except")
        if is_pass_only(node.body):
            yield _finding(context, path, node, "swallowed_exception")
    elif isinstance(node, ast.BoolOp):
        parts = _any_guard_parts(node)
        if parts is not None:
            yield _finding(context, path, node, "redundant_any_guard", parts)


def _finding(
    context: AnalysisContext, path: str, node: ast.AST, kind: str,
    parts: tuple[ast.Call, ast.Call] | None = None,
) -> dict:
    message, question = PATTERNS[kind]
    item = {"path": path, "line": node.lineno, "kind": kind, "message": message}
    related = ()
    pattern = None
    if parts is not None:
        guard, aggregate = parts
        item["expression"] = ast.unparse(node)
        related = (LocatedNode(path, guard), LocatedNode(path, aggregate))
        pattern = {"matched": {
            "bool": source_code(context, path, guard),
            "any": source_code(context, path, aggregate),
        }}
    return kind_finding(
        context, item, detector_ids=DETECTOR_IDS, indicator_version=INDICATOR_VERSION,
        path=path, node=node, related_nodes=related, pattern=pattern, inspection_question=question,
    )


def any_guard(node: ast.AST) -> bool:
    """Recognize an explicit emptiness guard over the same ``any`` input."""

    return _any_guard_parts(node) is not None


redundant_any_guard = any_guard


def _any_guard_parts(node: ast.AST) -> tuple[ast.Call, ast.Call] | None:
    match node:
        case ast.BoolOp(op=ast.And(), values=[
            ast.Call(func=ast.Name(id="bool"), args=[ast.Name(id=name)], keywords=[]) as guard,
            ast.Call(func=ast.Name(id="any"), args=[iterable], keywords=[]) as aggregate,
        ]):
            if _iterated_name(iterable) == name:
                return guard, aggregate
    return None


def _iterated_name(iterable: ast.expr) -> str | None:
    """Follow at most one synchronous generator and one zero-argument mapping view."""

    if isinstance(iterable, ast.GeneratorExp):
        if len(iterable.generators) != 1 or iterable.generators[0].is_async:
            return None
        iterable = iterable.generators[0].iter
    match iterable:
        case ast.Name(id=name):
            return name
        case ast.Call(func=ast.Attribute(value=ast.Name(id=name), attr=view), args=[], keywords=[]):
            if view in {"values", "keys", "items"}:
                return name
    return None


def is_broad_except(node: ast.AST) -> bool:
    if isinstance(node, ast.Name) and node.id in {"Exception", "BaseException"}:
        return True
    if isinstance(node, ast.Tuple):
        return any(is_broad_except(elt) for elt in node.elts)
    return False


def is_pass_only(body: list[ast.stmt]) -> bool:
    return len(body) == 1 and isinstance(body[0], ast.Pass)


def is_logged_error(node: ast.Call) -> bool:
    func = node.func
    if not isinstance(func, ast.Attribute) or not isinstance(func.value, ast.Name):
        return False
    if func.value.id == "logging" and func.attr in {"exception", "error"}:
        return True
    return func.value.id == "logger" and func.attr == "exception"


__all__ = [
    "DETECTOR_IDS",
    "FACTOR",
    "INDICATOR_ID",
    "INDICATOR_VERSION",
    "analyze",
    "any_guard",
    "is_broad_except",
    "is_logged_error",
    "is_pass_only",
    "redundant_any_guard",
]
