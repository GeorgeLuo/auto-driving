"""Text and JSON for a plugin stream. No host reads and no writes of its own."""

from __future__ import annotations

import json

from autonomy.decision_cycle.memory.interface import BOUNDS, EPOCH_ID, HEALTH, RECORD_COUNT
from autonomy.runtime.frame_loop import LATEST_JSON_PATH
from autonomy.runtime.report import HostReport

from ...hosts.publications.frame_publication import perception_text_from_publication, presets_text
from ...hosts.views.models import ViewState
from ..step_formatting import format_step_record, format_step_timing
from .models import StreamEvent

_PERCEPTION_PAGES = (("view", ""),)
_MEMORY_PAGES = (("memory map", "/memory"), ("perception view", "/perception"))
_DECISION_PAGES = (("perception view", "/perception"),)


def render_stream(event: StreamEvent, *, json_output: bool) -> str:
    """The terminal screen, or one JSON probe line without its trailing newline.

    The event carries the probe, its frame publication and any view addresses.
    """

    if json_output:
        return json.dumps(event.live, sort_keys=True)
    if event.step == "perception":
        return _perception_screen(event)
    if event.step == "memory":
        return _memory_screen(event)
    return _decision_screen(event)


def _perception_screen(event: StreamEvent) -> str:
    """Show the probe verdict and the host's latest cycle."""

    live = event.live
    publication = event.publication
    if publication is None:
        report = health = age_ms = None
        text = ""
    else:
        report = publication.report
        health = publication.health
        age_ms = publication.result_age_ms
        text = perception_text_from_publication(publication)

    if report is None:
        steering = throttle = reason = cycle_ms = None
    else:
        application = report.application
        steering, throttle, reason = application.steering, application.throttle, application.reason
        cycle_ms = (report.values.timing or {}).get("duration_ms")
    lines = [
        "automa perception stream",
        "",
        f"host: {event.host_name}",
        f"url: {event.base_url}",
        f"status: {live.get('status', 'unknown')}",
        *([f"error: {live['error']}"] if live.get("error") else []),
        f"presets: {presets_text(live.get('presets'))}  mode: {_shown(live.get('mode'))}",
        f"control: steering={_shown(steering)}  throttle={_shown(throttle)}  reason={_shown(reason)}",
        f"cadence: cycle_ms={_shown(cycle_ms)}  age_ms={_shown(age_ms)}",
        (
            f"latest: frame={_shown(live.get('frame_id'), 'none')}  "
            f"captured_at_ms={_shown(live.get('captured_at_ms'))}  "
            f"signals={_shown(live.get('signal_count'))}  "
            f"things={_shown(live.get('thing_count'))}"
        ),
        *_view_lines(event.view, *_PERCEPTION_PAGES),
        f"publication: {health or 'unavailable'}  json: {LATEST_JSON_PATH}",
        "",
        "latest perception",
        "-----------------",
        text.strip() or "(no latest perception yet)",
    ]
    return "\n".join(lines)


def _decision_screen(event: StreamEvent) -> str:
    live = event.live
    report = event.publication.report if event.publication is not None else None
    # A stale or raised frame keeps its records under the reason it is not live.
    parts = [] if live.get("status") == "live" else [str(live.get("error") or "")]
    if "freshness" in live and report is not None:
        parts.append(_format_stream_frame(event.step, live, report))
    if event.view is not None:
        parts.extend(["", *_view_lines(event.view, *_DECISION_PAGES)])
    return "\n".join(parts)


def _format_stream_frame(step: str, frame: dict[str, object], report: HostReport) -> str:
    freshness = frame["freshness"]
    lines = [
        f"{step.capitalize()} stream: {frame['host_name']} frame={frame['frame_id']} "
        f"run={frame['run_id']} age_ms={freshness['age_ms']} max_age_ms={freshness['max_age_ms']}",
        f"Generation: {frame['generation_id']}",
        f"Plugins: {', '.join(frame['plugins']) or 'none'}",
        *format_step_record(
            step, report.cycle.record(step), observation=report.cycle.observation, memory=report.cycle.memory,
        ),
    ]
    if step == "action":
        application = report.application
        lines.append(
            "Host application: "
            f"applied={str(application.applied).lower()} "
            f"mode={application.mode} reason={application.reason} "
            f"steering={application.steering} throttle={application.throttle}"
        )
    lines.append(format_step_timing(step, frame["timing"]))
    return "\n".join(lines)


def _memory_screen(event: StreamEvent) -> str:
    live = event.live
    status = str(live.get("status") or "unknown")
    lines = [f"Live memory: {event.host_name} [{status}]"]
    if live.get("endpoint"):
        lines.append(f"Endpoint: {live['endpoint']}")
    if live.get("mode") is not None:
        lines.append(f"Mode: {live['mode']}")
    if status == "live":
        lines.append(f"Applied plugins: {', '.join(live.get('plugin_ids', [])) or 'none'}")
        lines.extend(_plugin_ledger(plugin) for plugin in live.get("plugins", []))
        lines.append(f"Evidence publisher: {live.get('evidence_publisher') or 'none'}")
        if live.get("last_duration_ms") is not None:
            lines.append(f"Last duration: {live['last_duration_ms']} ms")
    elif live.get("error"):
        lines.append(f"Detail: {live['error']}")
    if event.view is not None:
        lines.extend(["", *_view_lines(event.view, *_MEMORY_PAGES)])
    return "\n".join(lines)


def _plugin_ledger(ledger: dict[str, object]) -> str:
    """One plugin's ledger health, epoch, records and any bounds."""

    line = (
        f"  {ledger['plugin_id']}: health={ledger.get(HEALTH) or 'unknown'} "
        f"epoch={ledger.get(EPOCH_ID) or '-'} records={ledger.get(RECORD_COUNT)}"
    )
    bounds = ledger.get(BOUNDS)
    if isinstance(bounds, dict) and bounds:
        line += (
            f" max_records={bounds.get('max_records')} "
            f"max_age_ms={bounds.get('max_age_ms')} "
            f"eviction={bounds.get('eviction_policy')}"
        )
    return line


def _shown(value: object, default: str = "unknown") -> object:
    return default if value is None else value


def _view_lines(view: ViewState | None, *pages: tuple[str, str]) -> list[str]:
    """Each ``(label, route)`` page, then the action view. An absent view shows nothing."""

    if view is None:
        return []
    return [*(_page_line(label, view.url, view.error, route) for label, route in pages), _action_line(view)]


def _action_line(view: ViewState) -> str:
    if view.url is None or view.decision_page is None:
        return _page_line("action view", None, view.error or view.decision_error or "no action yet")
    line = f"action view: {view.url.rstrip('/')}{view.decision_page}"
    return f"{line}  (latest unavailable: {view.decision_error})" if view.decision_error else line


def _page_line(label: str, url: str | None, error: str | None, route: str = "") -> str:
    if url:
        return f"{label}: {url.rstrip('/') + route if route else url}"
    return f"{label}: unavailable ({error})" if error else f"{label}: unavailable"
