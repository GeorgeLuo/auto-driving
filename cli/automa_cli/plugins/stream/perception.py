"""Live perception from the host's latest observation publication."""

from __future__ import annotations

from autonomy.runtime.frame_loop import FramePublication

from ...hosts.publications.frame_publication import (
    perception_duration_ms,
    publication_presets,
    step_unavailable,
)


def probe_perception(publication: FramePublication) -> dict[str, object]:
    """Keep the latest frame's fields even when it is stale or the cycle raised."""

    report = publication.report
    probe: dict[str, object] = {
        "health": publication.health or "unknown",
        "presets": publication_presets(publication),
        "mode": None if report is None else report.application.mode,
    }
    if report is not None:
        perception = report.cycle.perception
        probe.update(
            frame_id=report.frame_id,
            frame_index=report.frame_index,
            captured_at_ms=report.timestamp_ms,
            perception_completed_at_ms=report.published_at_ms,
            perception_duration_ms=perception_duration_ms(publication),
            age_ms=publication.result_age_ms,
            signal_count=None if perception is None else len(perception.signals),
            thing_count=None if perception is None else len(perception.things),
            perception=None if perception is None else perception.to_dict(),
        )
    unavailable = step_unavailable(publication, "perception")
    if unavailable is not None:
        return {**probe, "status": unavailable[0], "error": unavailable[1]}
    return {**probe, "status": "live"}
