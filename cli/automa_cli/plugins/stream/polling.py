"""The refresh loop shared by every step stream."""

from __future__ import annotations

import time
from collections.abc import Callable

from .models import StreamEvent, StreamResult


def poll_events(
    *,
    probe: Callable[[], StreamEvent],
    refresh_s: float,
    once: bool,
    emit: Callable[[StreamEvent], None],
) -> StreamResult:
    """Probe, emit one event, and sleep until ``once`` or the caller stops it.

    ``once`` exits 0 only when the probe is live. A keyboard interrupt exits 130
    with an empty message. The caller renders and writes each event. This loop
    does not clear a terminal, choose JSON, or open a view.
    """

    try:
        while True:
            event = probe()
            emit(event)
            if once:
                live = event.live
                status = str(live.get("status") or "unknown")
                if status == "live":
                    return StreamResult(exit_code=0, live=live)
                diagnostic = str(live.get("error") or f"{event.step} stream is not live (status={status})")
                return StreamResult(exit_code=2, message=diagnostic, live=live)
            time.sleep(max(0.1, float(refresh_s)))
    except KeyboardInterrupt:
        return StreamResult(exit_code=130)
