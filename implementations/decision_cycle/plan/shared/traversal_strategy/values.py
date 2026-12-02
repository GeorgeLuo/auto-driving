"""The safety filter's verdict on the mission's active candidate.

The plan plugin filters the candidate ``Mission.active_plugin`` names: it keeps
the command (``feasible``), modifies it and returns a composed plan
(``filtered``), or idles because no admissible command exists (``rejected``) or
no candidate was active (``no_candidate``). The proposal step runs before the
plan, so the phase machine reads this verdict one tick later; a rejection sends
it to its safe-hold phase.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Literal

from implementations.decision_cycle.shared.units import ActionSeconds, Ticks

FilterStatus = Literal["feasible", "filtered", "rejected", "no_candidate"]


@dataclass(frozen=True)
class FilterOutcome:
    frame_index: Ticks
    status: FilterStatus
    barrier: ActionSeconds | None  # the clearance left after braking, along the swept heading
    slack: ActionSeconds | None  # how far the filter relaxed the barrier
    reason: str
