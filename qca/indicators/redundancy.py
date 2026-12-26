"""Repeated branches and approximate callable clones in Python syntax trees."""

from __future__ import annotations

import ast
import hashlib
from collections import defaultdict
from functools import partial
from typing import Any, NamedTuple

from .context import AnalysisContext
from .evidence import LocatedNode
from .report import kind_finding, measured_factor, source_code


FACTOR = "redundancy"
INDICATOR_ID = "structure.redundancy"
INDICATOR_VERSION = "1"
DETECTOR_IDS = {
    "repeated_branch": f"{INDICATOR_ID}.repeated_branch",
    "callable_clone": f"{INDICATOR_ID}.callable_clone",
}


Function = ast.FunctionDef | ast.AsyncFunctionDef
_finding = partial(
    kind_finding,
    detector_ids=DETECTOR_IDS,
    indicator_version=INDICATOR_VERSION,
    inspection_question="Inspect identifier usage and behavior before sharing this candidate.",
)


class Occurrence(NamedTuple):
    path: str
    function: Function


def analyze(context: AnalysisContext) -> dict[str, object]:
    """Only build occurrence details for callables with a matching body."""

    groups: defaultdict[str, list[Occurrence]] = defaultdict(list)
    branches = []
    for path, tree in context.trees().items():
        for node in ast.walk(tree):
            if isinstance(node, Function) and not is_trivial_callable(node):
                groups[callable_digest(node)].append(Occurrence(path, node))
            elif isinstance(node, ast.If) and repeated_branch(node):
                branches.append(_branch_finding(context, path, node))

    clones = [group for group in groups.values() if len(group) > 1]
    return measured_factor(
        {
            "clone_group_count": len(clones),
            "cloned_callable_count": sum(map(len, clones)),
            "repeated_branch_count": len(branches),
            "duplicate_ast_loc": sum(logical_stmt_count(group[0].function) * (len(group) - 1) for group in clones),
        },
        branches + [_clone_finding(context, group) for group in clones],
        ["Identifier normalization is approximate; renamed locals may still look identical."],
    )


def _branch_finding(context: AnalysisContext, path: str, node: ast.If) -> dict:
    item = {
        "path": path,
        "line": node.lineno,
        "kind": "repeated_branch",
        "message": "If body and else branch have identical statement structure.",
    }
    return _finding(
        context, item, path=path, node=node,
        related_nodes=[LocatedNode(path, statement) for statement in node.body + node.orelse],
        pattern={
            "branches": {
                "body": [source_code(context, path, statement) for statement in node.body],
                "orelse": [source_code(context, path, statement) for statement in node.orelse],
            },
            "shared_statement_structure": [ast.dump(statement) for statement in node.body],
        },
    )


def _clone_finding(context: AnalysisContext, group: list[Occurrence]) -> dict:
    matches = sorted(group, key=lambda match: (match.path, match.function.lineno, match.function.name))
    path, node = matches[0]
    occurrences = [
        {
            "path": file, "line": function.lineno, "end_line": function.end_lineno,
            "name": function.name, "code": ast.unparse(function),
            "identifier_usage": identifier_usage(function),
        }
        for file, function in matches
    ]
    names = ", ".join(function.name for _, function in matches)
    usage_patterns = {tuple(item["identifier_usage"]["pattern"]) for item in occurrences}
    item = {
        "path": path,
        "line": node.lineno,
        "kind": "callable_clone",
        "message": (
            f"Approximate callable structure matches across {len(matches)} callables: {names}; "
            "inspect identifier usage before sharing behavior."
        ),
        "identifier_usage_differs": len(usage_patterns) > 1,
        "match_basis": "AST with all Name identifiers and parameter names erased",
        "limitation": "Identifier usage records spelling equality in AST walk order, not lexical binding or behavioral equivalence.",
        "occurrences": occurrences,
        "paths": [file for file, _ in matches],
    }
    return _finding(
        context, item, path=path, node=node,
        related_nodes=[LocatedNode(file, function) for file, function in matches[1:]],
        pattern={"matched_occurrences": [
            {"path": file, "name": function.name, "code": source_code(context, file, function)}
            for file, function in matches
        ]},
    )


def repeated_branch(node: ast.AST) -> bool:
    """Return whether an ``if`` has identical multi-statement branches."""

    if not isinstance(node, ast.If):
        return False
    if len(node.body) < 2 or len(node.orelse) < 2:
        return False
    body_dump = [ast.dump(stmt, include_attributes=False) for stmt in node.body]
    else_dump = [ast.dump(stmt, include_attributes=False) for stmt in node.orelse]
    return body_dump == else_dump


def is_callable_clone(left: Function, right: Function) -> bool:
    """Return whether two nontrivial callables have the same normalized AST."""

    return (
        not is_trivial_callable(left)
        and not is_trivial_callable(right)
        and callable_digest(left) == callable_digest(right)
    )


callable_clone = is_callable_clone


def identifier_usage(node: Function) -> dict[str, list[str] | list[int]]:
    """Expose equality distinctions discarded by broad clone matching."""

    names: dict[str, int] = {}
    pattern: list[int] = []
    for child in ast.walk(node):
        if isinstance(child, ast.Name):
            name = child.id
        elif isinstance(child, ast.arg):
            name = child.arg
        else:
            continue
        pattern.append(names.setdefault(name, len(names)))
    return {"names": list(names), "pattern": pattern}


def is_trivial_callable(node: Function) -> bool:
    """Return whether a callable contains only a stub-like trivial statement."""

    if len(node.body) != 1:
        return False
    stmt = node.body[0]
    if isinstance(stmt, ast.Pass):
        return True
    if (
        isinstance(stmt, ast.Expr)
        and isinstance(stmt.value, ast.Constant)
        and stmt.value.value is ...
    ):
        return True
    return isinstance(stmt, ast.Return) and isinstance(stmt.value, ast.Constant)


def callable_digest(node: Function) -> str:
    """Return the legacy normalized callable digest."""

    normalized = _NameNormalizer().visit(_copy_ast(node))
    assert isinstance(normalized, (ast.FunctionDef, ast.AsyncFunctionDef))
    normalized.name = "_"
    payload = ast.dump(normalized, include_attributes=False)
    return hashlib.sha256(payload.encode("utf-8")).hexdigest()


def logical_stmt_count(node: Function) -> int:
    return sum(
        1
        for child in ast.walk(node)
        if isinstance(child, ast.stmt) and child is not node
    )


class _NameNormalizer(ast.NodeTransformer):
    """Replace Name ids and parameter names; keep Attribute.attr intact."""

    def visit_Name(self, node: ast.Name) -> ast.Name:
        return ast.Name(id="_n", ctx=node.ctx)

    def visit_arg(self, node: ast.arg) -> ast.arg:
        self.generic_visit(node)
        return ast.arg(arg="_n", annotation=node.annotation)


def _copy_ast(node: Any) -> Any:
    if isinstance(node, ast.AST):
        return type(node)(**{field: _copy_ast(getattr(node, field)) for field in node._fields})
    if isinstance(node, list):
        return [_copy_ast(item) for item in node]
    return node


__all__ = [
    "DETECTOR_IDS",
    "FACTOR",
    "INDICATOR_ID",
    "INDICATOR_VERSION",
    "analyze",
    "callable_clone",
    "callable_digest",
    "identifier_usage",
    "is_callable_clone",
    "is_trivial_callable",
    "logical_stmt_count",
    "repeated_branch",
]
