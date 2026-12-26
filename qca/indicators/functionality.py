"""Independent stub and unreachable-code indicators."""

from __future__ import annotations

import ast
from collections import Counter
from collections.abc import Iterator
from dataclasses import dataclass
from typing import TypeGuard

from .context import AnalysisContext
from .report import kind_finding, measured_factor


FACTOR = "functionality"
INDICATOR_ID = "structure.functionality"
INDICATOR_VERSION = "2"
DETECTOR_IDS = {
    "stub": f"{INDICATOR_ID}.stub",
    "unreachable": f"{INDICATOR_ID}.unreachable",
}


def analyze(context: AnalysisContext) -> dict[str, object]:
    """Measure stubs and obvious same-body unreachable statements."""

    findings = [
        item
        for path, tree in context.trees().items()
        for item in _findings(context, path, tree)
    ]
    counts = Counter(item["kind"] for item in findings)
    return measured_factor(
        {f"{kind}_count": counts[kind] for kind in DETECTOR_IDS},
        findings,
        ["Only module-level classes with direct protocol bases or explicit abstract decorators from unshadowed imports are recognized; inspect other intentional hooks before removing code."],
    )


def _findings(context: AnalysisContext, path: str, tree: ast.Module) -> Iterator[dict]:
    declarations = _contract_declarations(tree)
    for node in ast.walk(tree):
        if node not in declarations and stub(node):
            yield _finding(context, path, node, "stub", f"Stub callable observed: {node.name}.", name=node.name)
        for attr in ("body", "orelse", "finalbody"):
            block = getattr(node, attr, None)
            if isinstance(block, list):
                for stmt in collect_unreachable(block):
                    yield _finding(
                        context, path, stmt, "unreachable",
                        "Statement appears after a terminal return or raise in the same body list.",
                    )


def _finding(context: AnalysisContext, path: str, node: ast.stmt, kind: str, message: str, **details: str) -> dict:
    item = {"path": path, "line": node.lineno, "kind": kind, "message": message, **details}
    return kind_finding(
        context, item, detector_ids=DETECTOR_IDS, indicator_version=INDICATOR_VERSION,
        path=path, node=node,
        inspection_question="Inspect intentional hooks, protocols, and control-flow intent before changing this code.",
    )


def _contract_declarations(tree: ast.Module) -> set[ast.AST]:
    """Methods of module-level protocol classes, and methods marked abstract."""

    protocol = _imported_name(tree, {"typing", "typing_extensions"}, "Protocol")
    abstract = _imported_name(tree, {"abc"}, "abstractmethod")
    declarations: set[ast.AST] = set()
    for node in tree.body:
        if not isinstance(node, ast.ClassDef):
            continue
        methods = [child for child in node.body if isinstance(child, (ast.FunctionDef, ast.AsyncFunctionDef))]
        if any(protocol.matches(base) for base in node.bases):
            declarations.update(methods)
        declarations.update(
            method for method in methods if any(abstract.matches(decorator) for decorator in method.decorator_list)
        )
    return declarations


@dataclass(frozen=True)
class _ImportedName:
    """The local spellings of ``module.name``: bound directly, or through its module."""

    name: str
    direct: frozenset[str] = frozenset()
    modules: frozenset[str] = frozenset()

    def matches(self, node: ast.AST) -> bool:
        if isinstance(node, ast.Subscript):
            node = node.value  # A generic base such as Protocol[T].
        if isinstance(node, ast.Name):
            return node.id in self.direct
        if not isinstance(node, ast.Attribute) or node.attr != self.name:
            return False
        return isinstance(node.value, ast.Name) and node.value.id in self.modules


def _imported_name(tree: ast.Module, modules: set[str], name: str) -> _ImportedName:
    """How module-level code refers to ``name`` from ``modules``, ignoring shadowed bindings.

    A star import could rebind anything, so it leaves the name unrecognized.
    """

    direct, qualified, shadowed = set(), set(), set()
    for node in tree.body:
        if isinstance(node, (ast.Import, ast.ImportFrom)):
            bindings = _import_bindings(node, modules, name)
            if bindings is None:
                return _ImportedName(name)
            imported, module_names, other_names = bindings
            direct.update(imported)
            qualified.update(module_names)
            shadowed.update(other_names)
        elif isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            shadowed.add(node.name)
        elif isinstance(node, (ast.Assign, ast.AnnAssign, ast.AugAssign)):
            shadowed.update(child.id for child in ast.walk(node) if isinstance(child, ast.Name) and isinstance(child.ctx, ast.Store))
    return _ImportedName(name, frozenset(direct - shadowed), frozenset(qualified - shadowed))


def _import_bindings(node: ast.Import | ast.ImportFrom, modules: set[str], name: str) -> tuple[set[str], set[str], set[str]] | None:
    """Split an import's bindings into ``name`` itself, the modules, and anything else; None for a star import."""

    if any(alias.name == "*" for alias in node.names):
        return None
    if isinstance(node, ast.Import):
        bound = [(alias.asname or alias.name.split(".")[0], alias.name in modules) for alias in node.names]
        return set(), {binding for binding, module in bound if module}, {binding for binding, module in bound if not module}
    # Only an absolute import from one of ``modules`` binds ``name`` itself.
    from_modules = node.level == 0 and node.module in modules
    bound = [(alias.asname or alias.name, from_modules and alias.name == name) for alias in node.names]
    return {binding for binding, own in bound if own}, set(), {binding for binding, own in bound if not own}


def stub(node: ast.AST) -> TypeGuard[ast.FunctionDef | ast.AsyncFunctionDef]:
    """Recognize a lone pass, ellipsis or explicit not-implemented raise."""

    if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
        return False
    match node.body:
        case [ast.Pass()]:
            return True
        case [ast.Expr(value=ast.Constant(value=value))]:
            return value is ...
        case [ast.Raise(exc=exc)]:
            target = exc.func if isinstance(exc, ast.Call) else exc
            return isinstance(target, ast.Name) and target.id in {"NotImplementedError", "NotImplemented"}
        case _:
            return False


def is_terminal(node: ast.AST) -> bool:
    """Return whether a statement terminates the current body scan."""

    return isinstance(node, (ast.Return, ast.Raise))


def collect_unreachable(body: list[ast.stmt]) -> tuple[ast.stmt, ...]:
    """Return statements after the first return/raise in one body list."""

    for index, stmt in enumerate(body):
        if is_terminal(stmt):
            return tuple(body[index + 1:])
    return ()


def unreachable(body: list[ast.stmt]) -> bool:
    """Return whether a body contains at least one obviously unreachable statement."""

    return bool(collect_unreachable(body))


__all__ = [
    "DETECTOR_IDS",
    "FACTOR",
    "INDICATOR_ID",
    "INDICATOR_VERSION",
    "analyze",
    "collect_unreachable",
    "is_terminal",
    "stub",
    "unreachable",
]
