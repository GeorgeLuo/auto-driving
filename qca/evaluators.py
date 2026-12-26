"""QCA's own evaluators, returning the findings shape of ``qca.evaluation``."""

from __future__ import annotations

from collections.abc import Sequence
from pathlib import Path

from .analyzer import AnalyzerConfig, CallableMetrics, analyze_sources
from .evaluation import Finding, Location, finding, location

COMPLEXITY = {
    "cyclomatic_complexity": (10, "Could this function make fewer decisions, or name the ones it makes?"),
    "logical_loc": (50, "Could this function be shorter, or split along its steps?"),
    "max_nesting": (5, "Could early exits or extracted steps flatten this nesting?"),
}
PATTERNS = frozenset({"opaque_conditional", "redundant_any_guard", "swallowed_exception"})
# Plain string equality (string_expected_assertion) is left out: about one test assertion
# in four compares a string, too many to review one by one.
TEST_CANDIDATES = frozenset({
    "literal_assertion", "tautological_assertion", "assignment_readback", "formatted_literal_assertion",
    "private_import", "private_helper_call",
})


def structure(tree: Path, paths: Sequence[str]) -> list[Finding]:
    """Complex callables, conditional and error-handling patterns, clones and weak tests in Python ``paths``."""

    sources = {
        path: (tree / path).read_text(encoding="utf-8", errors="replace")
        for path in paths
        if path.endswith((".py", ".pyi"))
    }
    if not sources:
        return []
    report = analyze_sources(sources, config=AnalyzerConfig(languages=("python",)))
    factors = report.factors
    candidates = [
        *(item for item in factors["patterns"]["findings"] if item["kind"] in PATTERNS),
        # Ruff reports syntax errors. The QCA parse diagnostic has no AST location.
        *(item for item in factors["redundancy"]["findings"] if item["kind"] != "syntax_error"),
        *(item for item in factors["test_effectiveness"]["findings"] if item["kind"] in TEST_CANDIDATES),
    ]
    return [_candidate(item) for item in candidates] + complexity_findings(report.head.callables)


def complexity_findings(callables: Sequence[CallableMetrics]) -> list[Finding]:
    findings = []
    for item in callables:
        for metric, (limit, question) in COMPLEXITY.items():
            value = getattr(item, metric)
            if value > limit:
                findings.append(finding(
                    "qca", f"structure.complexity.{metric}",
                    location(item.path, item.start_line, item.end_line, item.qualified_name),
                    question, measure={"value": value, "limit": limit},
                ))
    return findings


def _candidate(item: dict) -> Finding:  # A factor finding from a QCA report.
    evidence = item["evidence"]
    return finding(
        "qca",
        item["indicator"]["id"],
        _location(evidence["primary"]),
        evidence["inspection_question"],
        evidence={**evidence["pattern"], "uncertainty": evidence["uncertainty"]},
        related=[_location(block) for block in evidence["related"]],
    )


def _location(block: dict) -> Location:  # An evidence block from a QCA report.
    span = block["range"]
    return location(block["path"], span["start"]["line"], span["end"]["line"], ".".join(block["symbols"]))
