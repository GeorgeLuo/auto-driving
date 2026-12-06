"""Sub-goals kept until they have done their job.

A plugin works out where to drive next from thresholds on what it sees: how
far away the view is, whether a place is in sight. Driving toward one answer
can carry the body back across the threshold and bring back the other, so the
body rocks between two goals and gets nowhere. A sub-goal is kept, as an
opening approach is, until it is reached, no clear arc leads to it, the
objective it serves changes, or it has been held for ``COMMIT_TICKS``
decisions.
"""

from __future__ import annotations

import math
from collections.abc import Callable, Hashable
from dataclasses import dataclass
from typing import TypeVar

from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix, SpatialContract

COMMIT_TICKS = 45  # decisions a sub-goal is kept before it is chosen afresh

Driven = TypeVar("Driven")


@dataclass(frozen=True)
class Subgoal:
    """Where to drive for ``objective``, the heading to arrive at, what the goal is, and when it was chosen."""

    objective: Hashable
    point: tuple[float, float]
    heading: float | None
    label: str
    since: int


def kept_subgoal(memory: SharedMemory | None, key: str, objective: Hashable, contract: SpatialContract, *,
                 tolerance: float, heading_tolerance: float) -> Subgoal | None:
    """The sub-goal kept for ``objective``, unless it has been reached or held long enough."""
    held = None if memory is None else memory.get(key)
    fix = contract.origin_fix
    if not isinstance(held, Subgoal) or fix is None:
        return None
    current = held.objective == objective and contract.frame_index - held.since < COMMIT_TICKS
    return held if current and not _reached(held, fix, tolerance, heading_tolerance) else None


def _reached(subgoal: Subgoal, fix: OriginFix, tolerance: float, heading_tolerance: float) -> bool:
    there = math.hypot(subgoal.point[0] - fix.x, subgoal.point[1] - fix.z) <= tolerance
    facing = subgoal.heading is None or abs(math.remainder(subgoal.heading - fix.heading, math.tau)) <= heading_tolerance
    return there and facing


def drive_committed(
    memory: SharedMemory | None, key: str, objective: Hashable, contract: SpatialContract, *,
    choose: Callable[[], tuple[tuple[float, float], float | None, str]],
    drive: Callable[[Subgoal], Driven | None], tolerance: float, heading_tolerance: float,
) -> Driven | None:
    """Drive toward the kept sub-goal, or toward a fresh choice when it is spent or no clear arc leads to it."""
    kept = kept_subgoal(memory, key, objective, contract, tolerance=tolerance, heading_tolerance=heading_tolerance)
    if kept is not None:
        driven = drive(kept)
        if driven is not None:
            return driven
    fresh = Subgoal(objective, *choose(), contract.frame_index)
    if memory is not None:
        memory[key] = fresh
    return drive(fresh)
