"""Independent functional-style and effect indicators."""

from __future__ import annotations

import ast
from collections import Counter
from collections.abc import Iterator
from typing import TypeGuard

from .context import AnalysisContext
from .report import kind_finding, measured_factor


FACTOR = "functional_style"
INDICATOR_ID = "structure.functional_style"
INDICATOR_VERSION = "1"
DETECTOR_IDS = {
    "mutable_default": f"{INDICATOR_ID}.mutable_default",
    "mutating_call": f"{INDICATOR_ID}.mutating_call",
    "open_call": f"{INDICATOR_ID}.open_call",
    "global_or_nonlocal": f"{INDICATOR_ID}.global_or_nonlocal",
    "attribute_write": f"{INDICATOR_ID}.attribute_write",
}
_MUTATING_METHODS = frozenset(
    {
        "append",
        "extend",
        "insert",
        "remove",
        "pop",
        "clear",
        "update",
        "add",
        "discard",
        "write",
        "close",
    }
)
_MUTABLE_CTORS = frozenset({"list", "dict", "set"})


def analyze(context: AnalysisContext) -> dict[str, object]:
    """Measure recognized mutable state and side-effect syntax."""

    findings = [
        item
        for path, tree in context.trees().items()
        for node in ast.walk(tree)
        for item in _findings(context, path, node)
    ]
    counts = Counter(item["kind"] for item in findings)
    return measured_factor(
        {
            "mutable_default_count": counts["mutable_default"],
            "mutating_call_count": counts["mutating_call"],
            "attribute_write_count": counts["attribute_write"],
            "global_or_nonlocal_count": counts["global_or_nonlocal"],
            "recognized_effect_count": len(findings),  # Includes open() calls.
        },
        findings,
        ["Absence of recognized effects does not prove purity."],
    )


def _findings(context: AnalysisContext, path: str, node: ast.AST) -> Iterator[dict]:
    if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
        for default in (*node.args.defaults, *node.args.kw_defaults):
            if mutable_default(default):
                yield _finding(context, path, default, "mutable_default", "Mutable default argument observed.")
    elif isinstance(node, ast.Call):
        if mutating_call(node):
            yield _finding(context, path, node, "mutating_call", f"Mutating method call observed: {node.func.attr}.")
        elif open_call(node):
            yield _finding(context, path, node, "open_call", "open() call observed.")
    elif isinstance(node, (ast.Global, ast.Nonlocal)):
        yield _finding(context, path, node, "global_or_nonlocal", f"{type(node).__name__.lower()} statement observed.")
    elif isinstance(node, (ast.Assign, ast.AnnAssign, ast.AugAssign)):
        for target in _assigned_attributes(node):
            yield _finding(context, path, target, "attribute_write", f"Attribute write observed: {target.attr}.")


def _assigned_attributes(node: ast.Assign | ast.AnnAssign | ast.AugAssign) -> Iterator[ast.Attribute]:
    if isinstance(node, ast.AnnAssign) and node.value is None:
        return
    targets = node.targets if isinstance(node, ast.Assign) else (node.target,)
    for target in targets:
        yield from attribute_write_targets(target)


def _finding(context: AnalysisContext, path: str, node: ast.expr | ast.stmt, kind: str, message: str) -> dict:
    item = {"path": path, "line": node.lineno, "kind": kind, "message": message}
    return kind_finding(
        context, item, detector_ids=DETECTOR_IDS, indicator_version=INDICATOR_VERSION,
        path=path, node=node,
        inspection_question="Inspect the owning boundary and intended state or resource lifetime before refactoring.",
    )


def mutable_default(node: ast.AST | None) -> TypeGuard[ast.expr]:
    """Return whether an argument default is a mutable literal or constructor."""

    if isinstance(node, (ast.List, ast.Dict, ast.Set)):
        return True
    return (
        isinstance(node, ast.Call)
        and isinstance(node.func, ast.Name)
        and node.func.id in _MUTABLE_CTORS
    )


def mutating_call(node: ast.AST) -> bool:
    """Return whether a call uses one of the legacy mutating method names."""

    return isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr in _MUTATING_METHODS


def open_call(node: ast.AST) -> bool:
    """Return whether a call targets the builtin-spelled ``open`` name."""

    return isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == "open"


def attribute_write_targets(target: ast.AST) -> tuple[ast.Attribute, ...]:
    """Return attribute targets in an assignment target tree."""

    if isinstance(target, ast.Attribute):
        return (target,)
    if isinstance(target, (ast.Tuple, ast.List)):
        return tuple(
            attribute
            for element in target.elts
            for attribute in attribute_write_targets(element)
        )
    return ()


def attribute_write(node: ast.AST) -> bool:
    """Return whether a node is or contains an attribute assignment target."""

    return bool(attribute_write_targets(node))


__all__ = [
    "DETECTOR_IDS",
    "FACTOR",
    "INDICATOR_ID",
    "INDICATOR_VERSION",
    "analyze",
    "attribute_write",
    "attribute_write_targets",
    "mutable_default",
    "mutating_call",
    "open_call",
]
