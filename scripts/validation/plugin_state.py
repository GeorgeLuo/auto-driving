"""Plugin state: a decision-cycle plugin keeps nothing on itself from one cycle to the next.

History that later frames need lives in shared memory (``autonomy/shared_memory.py``);
an instance holds only configuration and reusable resources, set when it is
constructed. This check reads each plugin class (a class with a ``plugin_id``
and a step method) and follows the calls its step methods and ``status`` make
on ``self``. A write to an attribute of ``self`` along those calls is a
finding: assigning, augmenting or deleting it, storing into it, calling a
mutating method on it, ``setattr``/``delattr`` on ``self``, or a ``global``
statement. Work done on another object (a per-call copy, a fresh worker built
inside the step) is not followed, so those patterns stay available.

Helpers in a ``shared`` directory are not plugins and are skipped; the step
runners in ``autonomy`` are not checked. It is a static check: state changed
through an alias or a helper function is not seen.

  python3 -m scripts.validation.plugin_state DIR_OR_FILE...   check any sources, such as a plugin collection
"""

from __future__ import annotations

import ast
import sys
from collections import deque
from collections.abc import Iterator
from pathlib import Path

from qca.evaluation import Finding, finding, location

Method = ast.FunctionDef | ast.AsyncFunctionDef

STEP_METHODS = frozenset({"perceive", "observe", "update", "propose", "plan", "decide"})
ENTRY_METHODS = STEP_METHODS | {"status"}
SETTERS = frozenset({"setattr", "__setattr__"})
DELETERS = frozenset({"delattr", "__delattr__"})
MUTATORS = frozenset({
    "append", "appendleft", "extend", "extendleft", "insert", "pop", "popleft", "popitem", "remove", "clear",
    "update", "setdefault", "add", "discard", "sort", "reverse", "rotate",
})


def retained_state(tree: Path, paths: list[str]) -> list[Finding]:
    """Findings for plugin classes in the Python files among ``paths``."""

    findings = []
    for path in paths:
        file = tree / path
        if not _plugin_source(path, file):
            continue
        try:
            module = ast.parse(file.read_text(encoding="utf-8"), filename=path)
        except (SyntaxError, UnicodeDecodeError):
            continue  # Ruff reports files that do not parse.
        findings.extend(_class_findings(path, module))
    return findings


def _class_findings(path: str, module: ast.Module) -> Iterator[Finding]:
    for plugin in (node for node in ast.walk(module) if isinstance(node, ast.ClassDef)):
        reported = set()
        for method in _reachable(plugin):
            for name, line in _writes(method):
                if name in reported:
                    continue
                reported.add(name)
                subject = "module state (global)" if name == "global" else f"`self.{name}`"
                yield finding(
                    "plugin-state",
                    "retained-state",
                    location(path, line),
                    f"Does {plugin.name}.{method.name} keep {subject} from one cycle to the next? "
                    "Plugins keep history in shared memory, not on the instance.",
                    status="blocking",
                    evidence={"plugin": plugin.name, "method": method.name, "attribute": name},
                )


def _plugin_source(path: str, file: Path) -> bool:
    if "shared" in Path(path).parts[:-1]:
        return False
    return file.suffix == ".py" and file.is_file()


def _declares_plugin_id(item: ast.stmt) -> bool:
    if isinstance(item, ast.Assign):
        targets = item.targets
    elif isinstance(item, ast.AnnAssign):
        targets = [item.target]
    else:
        return False
    return any(isinstance(target, ast.Name) and target.id == "plugin_id" for target in targets)


def _reachable(plugin: ast.ClassDef) -> Iterator[Method]:
    """Visit plugin entry methods in declaration order, then their helpers breadth first."""

    if not any(_declares_plugin_id(item) for item in plugin.body):
        return
    methods = {item.name: item for item in plugin.body if isinstance(item, Method)}
    if STEP_METHODS.isdisjoint(methods):
        return
    pending = deque(name for name in methods if name in ENTRY_METHODS)
    seen = set(pending)
    while pending:
        method = methods[pending.popleft()]
        yield method
        for node in ast.walk(method):
            name = _self_method(node)
            if name in methods and name not in seen:
                seen.add(name)
                pending.append(name)


def _self_method(node: ast.AST) -> str | None:
    """The method name of a ``self.name(...)`` call; None for anything else."""

    function = node.func if isinstance(node, ast.Call) else None
    if isinstance(function, ast.Attribute) and _is_self(function.value):
        return function.attr
    return None


def _writes(method: Method) -> Iterator[tuple[str, int]]:
    """Attributes of ``self`` the method writes, with the line of each write (``global`` for module state)."""

    for node in ast.walk(method):
        if isinstance(node, ast.Call):
            name = _call_write(node)
            if name is not None:
                yield name, node.lineno
        elif isinstance(node, ast.Global):
            yield "global", node.lineno
        else:
            names = (_self_attribute(element) for target in _targets(node) for element in _elements(target))
            yield from ((name, node.lineno) for name in names if name is not None)


def _targets(node: ast.AST) -> list[ast.expr]:
    """What an assignment, augmented or annotated assignment, or ``del`` writes; nothing for other nodes."""

    if isinstance(node, ast.Assign | ast.Delete):
        return node.targets
    if isinstance(node, ast.AugAssign | ast.AnnAssign) and node.value is not None:
        return [node.target]
    return []


def _call_write(node: ast.Call) -> str | None:
    """The attribute a mutator, ``setattr`` or ``delattr`` call writes on ``self``."""

    match node.func:
        case ast.Attribute(attr=operation, value=target) if operation in MUTATORS:
            return _self_attribute(target)
        case ast.Attribute(attr=operation, value=target):
            # Treat self.__setattr__(name, value) like setattr(self, name, value).
            arguments = [target, *node.args] if _is_self(target) else node.args
        case ast.Name(id=operation):
            arguments = node.args
        case _:
            return None
    if operation in SETTERS | DELETERS:
        return _attribute_name(operation, arguments, node.keywords)
    return None


def _attribute_name(operation: str, arguments: list[ast.expr], keywords: list[ast.keyword]) -> str | None:
    """The attribute set or deleted on self, or ``?`` when its name is computed."""

    if len(arguments) < 2 or not _is_self(arguments[0]):
        return None
    has_value = len(arguments) >= 3 or any(item.arg == "value" for item in keywords)
    if operation in SETTERS and not has_value:
        return None
    name = arguments[1]
    return name.value if isinstance(name, ast.Constant) and isinstance(name.value, str) else "?"


def _elements(target: ast.expr) -> Iterator[ast.expr]:
    if isinstance(target, ast.Tuple | ast.List):
        for element in target.elts:
            yield from _elements(element.value if isinstance(element, ast.Starred) else element)
    else:
        yield target


def _self_attribute(node: ast.expr) -> str | None:
    """The attribute of ``self`` at the root of ``self.a``, ``self.a.b`` or ``self.a[k]``; None otherwise."""

    while isinstance(node, ast.Attribute | ast.Subscript):
        if isinstance(node, ast.Attribute) and _is_self(node.value):
            return node.attr
        node = node.value
    return None


def _is_self(node: ast.expr) -> bool:
    return isinstance(node, ast.Name) and node.id == "self"


def _report_missing(targets: list[Path]) -> bool:
    missing = [target for target in targets if not target.is_file() and not target.is_dir()]
    for target in missing:
        print(f"{target}: not a file or directory", file=sys.stderr)
    return bool(missing)


def main(argv: list[str] | None = None) -> int:
    targets = [Path(item) for item in (sys.argv[1:] if argv is None else argv)]
    if not targets:
        print(__doc__.strip().splitlines()[-1].strip(), file=sys.stderr)
        return 2
    if _report_missing(targets):
        return 2
    findings = []
    for target in targets:
        root = target if target.is_dir() else target.parent
        files = sorted(target.rglob("*.py")) if target.is_dir() else [target]
        for item in retained_state(root, [file.relative_to(root).as_posix() for file in files]):
            item["location"]["path"] = (root / item["location"]["path"]).as_posix()
            findings.append(item)
    for item in findings:
        print(f"{item['location']['path']}:{item['location']['line']}: {item['question']}")
    return int(bool(findings))


if __name__ == "__main__":
    raise SystemExit(main())
