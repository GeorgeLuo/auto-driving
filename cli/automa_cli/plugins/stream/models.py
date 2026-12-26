"""Facts a plugin stream hands its command. No terminal text and no JSON."""

from __future__ import annotations

from dataclasses import dataclass
from typing import Any

from autonomy.runtime.frame_loop import FramePublication

from ...hosts.views.models import ViewState


@dataclass(frozen=True)
class StreamEvent:
    """A public probe, the frame it describes, and any local view addresses."""

    step: str
    live: dict[str, Any]
    publication: FramePublication | None = None
    view: ViewState | None = None
    host_name: str = ""
    base_url: str = ""


@dataclass(frozen=True)
class StreamResult:
    """How a stream ended.

    ``message`` is a user-visible sentence for a preflight or a non-live
    one-shot probe. A rendered frame is not stored here; the command renders
    each ``StreamEvent`` as it arrives. ``preflight`` failed before polling.
    """

    exit_code: int
    message: str = ""
    live: dict[str, Any] | None = None
    preflight: bool = False
