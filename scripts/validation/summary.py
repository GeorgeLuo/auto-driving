"""Render the automated checks for terminal and pull request readers."""

from __future__ import annotations

from collections.abc import Iterator

from qca.evaluation import ContextRecord, Document, EvaluationRecord, Finding
from scripts.validation import acceptance, review

LIMIT = 50


def render_summary(document: Document, totals: dict[str, list[tuple[int, int]]] | None = None,
                   shifts: dict[str, list[int]] | None = None) -> str:
    lines = ["## Python quality", "", _describe(document["context"]), "", "| Check | Result |", "| --- | --- |"]
    lines += [f"| {record['evaluator']} | {_outcome(record)} |" for record in document["evaluations"]]
    for status, title in (("blocking", "Blocking"), ("review", "Review questions")):
        rows = [item for item in document["findings"] if item["status"] == status]
        rows.sort(key=_pre_existing)
        lines += ["", f"### {title} ({len(rows)})", ""]
        lines.extend(_row(item) for item in rows[:LIMIT])
        if not rows:
            lines.append("None.")
        if len(rows) > LIMIT:
            lines += ["", f"Showing {LIMIT}; findings.json has all {len(rows)}."]
    if totals:
        lines += ["", "### Per-file totals, base → head (report only)", "",
                  f"| File | {' | '.join(review.COLUMNS)} |", f"| --- |{' --- |' * len(review.COLUMNS)}"]
        lines += [f"| `{path}` | {' | '.join(f'{base} → {head}' for base, head in counts)} |"
                  for path, counts in sorted(totals.items())]
    if shifts:
        lines += ["", "### Acceptance changes, base → head (report only)", "",
                  f"| Document | {' | '.join(acceptance.COLUMNS)} |", f"| --- |{' --- |' * len(acceptance.COLUMNS)}"]
        lines += [f"| `{name}` | {' | '.join(map(str, counts))} |" for name, counts in sorted(shifts.items())]
    return "\n".join(lines)


def _describe(context: ContextRecord) -> str:
    if context["form"] == "text":
        return f"Text evaluated as `{context['paths'][0]}`."
    if context["form"] == "files":
        return f"{len(context['paths'])} whole files."
    head = f"`{context['head'][:12]}`" if context["head"] else "the working tree"
    return (f"Change from `{str(context['base'])[:12]}` to {head}, {len(context['paths'])} changed files. "
            "Findings cover changed files and new findings elsewhere.")


def _outcome(record: EvaluationRecord) -> str:
    if record["status"] == "completed":
        return f"{record.get('findings', 0)} findings"
    detail = _plain(record.get("error", record.get("reason", ""))).replace("|", "\\|")
    return f"{record['status']}{'' if record['required'] else ' (informational)'}: {detail}"


def _pre_existing(item: Finding) -> bool:
    """Sorts a change's own findings first, so the row limit never hides them."""

    return item["evidence"].get("introduced") is False


def _row(item: Finding) -> str:
    place = item["location"]
    provenance = item["evidence"].get("introduced")
    label = "introduced" if provenance else "pre-existing"
    prefix = f"[{label}] " if provenance is not None else ""
    symbol = f" `{place['symbol']}`" if "symbol" in place else ""
    row = f"- {prefix}`{place['path']}:{place['line']}`{symbol} {item['tool']} `{item['rule']}`: {_plain(item['question'])}"
    return " ".join([row, *_details(item)])


def _details(item: Finding) -> Iterator[str]:
    """Show the evidence behind a question without changing how it matches the base."""

    measure = item["measure"]
    if measure and item["tool"] == "qca":
        yield f"({measure['value']} > {measure['limit']})"
    if item["related"]:
        other = item["related"][0]
        yield f"See `{other['path']}:{other['line']}`."
    match item["evidence"]:
        case {"matches": [{"symbol": name, "shared_calls": list(calls)}, *_]}:
            yield f"Calls shared with `{name}` include {_names(calls)}."
        case {"reasons": list(reasons), "predicate_count": count}:
            why = [f"{count} predicates" if reason == "too_many_predicates" else str(reason).replace("_", " ")
                   for reason in reasons]
            yield f"({', '.join(why)})"
        case {"new_functions": list(added)}:
            yield f"(base location, added {_names(added)})"
        case {"test_references": [first, *_]}:
            yield f"Test references include `{first}`."


def _names(names: list[str]) -> str:
    first = ", ".join(f"`{name}`" for name in names[:3])
    return first if len(names) <= 3 else f"{first} and {len(names) - 3} more"


def _plain(text: str) -> str:
    return " ".join(text.split())
