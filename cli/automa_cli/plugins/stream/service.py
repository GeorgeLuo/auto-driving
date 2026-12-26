"""Read one host publication per refresh for both the step stream and its local view."""

from __future__ import annotations

from collections.abc import Callable

from autonomy.decision_cycle.activation import DECISION_STEPS
from autonomy.runtime.frame_loop import FramePublication, LATEST_JSON_PATH

from ...hosts.discovery import runtime_base_url
from ...hosts.errors import RuntimeHostError
from ...hosts.publications.decision import DecisionSurfaceError, require_valid_activations
from ...hosts.publications.host_publications import fetch_frame_publication
from ...hosts.views.view_feed import ViewFeed
from ...releases.paths import bundle_paths
from ...shared.timestamps import timestamp_ms
from .decision import decision_error_probe, probe_decision
from .memory import probe_memory
from .models import StreamEvent, StreamResult
from .perception import probe_perception
from .polling import poll_events

STREAM_STEPS = ("perception", "memory", *DECISION_STEPS)


def stream_host(
    step: str,
    *,
    host_name: str,
    refresh_s: float,
    once: bool,
    timeout_s: float,
    serve_view: bool,
    emit: Callable[[StreamEvent], None],
) -> StreamResult:
    """Check staging before discovery for decision steps, then poll the host."""

    try:
        if step in DECISION_STEPS:
            timeout_s = max(0.1, float(timeout_s))
            require_valid_activations(bundle_paths(host_name), host_name=host_name, steps=DECISION_STEPS)
        base_url = runtime_base_url(host_name)
    except DecisionSurfaceError as exc:
        return StreamResult(exit_code=2, message=exc.message_text, live=decision_error_probe(exc), preflight=True)
    except RuntimeHostError as exc:
        live = {
            "schema": f"host_{step}_stream" if step in DECISION_STEPS else f"host_{step}_live",
            "host_name": host_name, "status": "unavailable", "error": str(exc), "probed_at_ms": timestamp_ms(),
        }
        return StreamResult(exit_code=2, message=str(exc), live=live, preflight=True)

    view = ViewFeed(host_name, base_url=base_url, timeout_s=timeout_s) if serve_view else None

    def probe() -> StreamEvent:
        publication, error = _read_publication(base_url, timeout_s=timeout_s, view=view)
        live = _probe_step(step, publication, host_name=host_name, base_url=base_url, error=error)
        return StreamEvent(
            step=step, live=live, publication=publication, host_name=host_name, base_url=base_url,
            view=None if view is None else view.state(),
        )

    try:
        return poll_events(probe=probe, refresh_s=refresh_s, once=once, emit=emit)
    finally:
        if view is not None:
            view.stop()


def _read_publication(
    base_url: str, *, timeout_s: float, view: ViewFeed | None,
) -> tuple[FramePublication | None, str | None]:
    if view is not None:
        publication, error = view.read_observation()
        view.publish(publication)
        return publication, error
    try:
        return fetch_frame_publication(base_url, timeout_s=timeout_s), None
    except OSError as exc:
        return None, str(exc)


def _probe_step(
    step: str, publication: FramePublication | None, *, host_name: str, base_url: str, error: str | None,
) -> dict[str, object]:
    if step in DECISION_STEPS:
        return probe_decision(step, publication, host_name=host_name, base_url=base_url, error=error)

    live: dict[str, object] = {
        "schema": f"host_{step}_live", "host_name": host_name,
        "endpoint": f"{base_url}{LATEST_JSON_PATH}", "probed_at_ms": timestamp_ms(),
    }
    if error is not None or publication is None:
        return {**live, "status": "error", "error": error or "No publication was read."}
    if step == "perception":
        return {**live, **probe_perception(publication)}
    return {**live, **probe_memory(publication, host_name=host_name)}
