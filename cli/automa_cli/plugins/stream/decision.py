"""Live proposal, plan, and action records from the host's decision publication."""

from __future__ import annotations

from copy import deepcopy

from autonomy.runtime.frame_loop import FramePublication
from autonomy.runtime.report import HostReport

from ...hosts.publications.decision import (
    DecisionSurfaceError,
    accept_decision_publication,
    decision_error_payload,
)
from ...hosts.publications.frame_publication import step_unavailable


def probe_decision(
    step: str, publication: FramePublication | None, *, host_name: str, base_url: str, error: str | None,
) -> dict[str, object]:
    """Keep the decision error schema for transport and report failures."""

    if error is not None or publication is None:
        detail = error or "No publication was read."
        return decision_error_probe(DecisionSurfaceError(
            "runtime_decision_unavailable",
            f"Could not read the decision publication at {base_url}: {detail}",
            host_name=host_name,
            details={"reason": "missing", "transport": detail},
        ))
    try:
        report = accept_decision_publication(publication, host_name=host_name)
    except DecisionSurfaceError as exc:
        return decision_error_probe(exc)
    return _decision_frame(step, publication, report)


def _decision_frame(step: str, publication: FramePublication, report: HostReport) -> dict[str, object]:
    """Keep the accepted report's records alongside any stale or raised status."""
    steps = report.values.activation.steps
    record = report.cycle.record(step)
    frame = {
        "schema": f"host_{step}_stream",
        "host_name": report.host_name,
        "run_id": report.run_id,
        "generation_id": report.generation_id,
        "frame_id": report.frame_id,
        "frame_index": report.frame_index,
        "timestamp_ms": report.timestamp_ms,
        # The host computes the result age on its own clock.
        "freshness": {"age_ms": publication.result_age_ms, "max_age_ms": publication.stale_after_ms},
        "plugins": list((steps.get(step) or {}).get("plugins") or []),
        "record": None if record is None else record.to_dict(),
        # The cycle's timing; a host that does not publish it leaves None.
        "timing": deepcopy(report.values.timing),
    }
    if step == "action":
        frame["application"] = report.application.to_dict()
    elif step == "proposal":
        frame["observation"] = None if report.cycle.observation is None else report.cycle.observation.to_dict()
        frame["memory"] = None if report.cycle.memory is None else report.cycle.memory.to_dict()
    unavailable = step_unavailable(publication, step)
    if unavailable is not None:
        return {**frame, "status": unavailable[0], "error": unavailable[1]}
    return {**frame, "status": "live"}


def decision_error_probe(exc: DecisionSurfaceError) -> dict[str, object]:
    """Return the same decision diagnostic during preflight and polling."""

    return {
        **decision_error_payload(
            error_code=exc.error_code, error=exc.message_text, exit_code=exc.exit_code,
            host_name=exc.host_name, details=exc.details,
        ),
        "status": "error",
    }
