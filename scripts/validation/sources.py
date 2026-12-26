"""Read and classify the Python sources inspected by validation."""

from __future__ import annotations

import ast
from collections.abc import Iterator, Sequence
from pathlib import Path

from qca.analyzer import classify_source


def read_sources(tree: Path, paths: Sequence[str]) -> Iterator[tuple[str, str, str]]:
    """Yield each maintained path, source text and QCA classification once."""

    seen: set[str] = set()
    for root in paths:
        target = tree / root
        for file in sorted(target.rglob("*.py")) if target.is_dir() else [target]:
            path = file.relative_to(tree).as_posix()
            if path in seen or file.suffix != ".py" or not file.is_file():
                continue
            seen.add(path)
            source = file.read_text(encoding="utf-8", errors="replace")
            kind = classify_source(path, source)
            if kind in {"production", "tooling/scripts", "tests"}:
                yield path, source, kind


def parse(source: str) -> ast.Module:
    """Leave syntax diagnostics to Ruff."""

    try:
        return ast.parse(source)
    except (SyntaxError, ValueError):
        return ast.Module(body=[], type_ignores=[])
