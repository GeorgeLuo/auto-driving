"""Live memory selected from the host's completed frame report."""

from __future__ import annotations

from autonomy.decision_cycle.timing import step_timing
from autonomy.runtime.frame_loop import FramePublication

from ...hosts.publications.frame_publication import FramePublicationError, read_frame_publication, step_unavailable
from ...hosts.step_activations import absent_step_error
from ...shared.memory_report import ledger_summary


def probe_memory(publication: FramePublication, *, host_name: str) -> dict[str, object]:
    """Select memory from the same completed report the other steps read."""

    try:
        report = read_frame_publication(publication, host_name=host_name)
    except FramePublicationError as exc:
        return {"status": "unavailable", "error": exc.message_text}
    memory = report.cycle.memory
    record = None if memory is None else memory.to_dict()
    probe = {
        "frame_id": report.frame_id, "generation_id": report.generation_id,
        "mode": report.application.mode, "record": record,
    }
    unavailable = step_unavailable(publication, "memory")
    if unavailable is not None:
        return {**probe, "status": unavailable[0], "error": unavailable[1]}
    if record is None:
        return {**probe, "status": "absent", "error": absent_step_error("memory", host_name)}
    plugins = record["plugins"]
    entry = step_timing(report.values.timing, "memory")
    return {
        **probe, "status": "live", "health": publication.health,
        "activation": report.values.activation.steps.get("memory") or {},
        "plugin_ids": [plugin["plugin_id"] for plugin in plugins],
        "plugins": [{**plugin, **ledger_summary(plugin["state"])} for plugin in plugins],
        "evidence_publisher": record["evidence_publisher"],
        "last_duration_ms": entry.get("duration_ms") if entry is not None else None,
    }
