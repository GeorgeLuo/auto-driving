"""The mission phase and the recovery episode, as strategy publishes them.

The phase machine runs first in the proposal step and names the plugin in
charge; the others read ``Mission`` and propose only when named, returning an
inactive candidate otherwise. Memory reads both values back on the next tick,
the one place understanding looks at strategy: it attributes contacts and
failed approaches to the target being attempted.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Literal

from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed
from implementations.decision_cycle.shared.units import Normalized, Probability, Ticks

Phase = Literal[
    "cold_start", "explore", "epistemic_probe", "loop_close", "recover", "safe_hold",
    "home", "dock", "stop", "stuck_reported",
]
Rung = Literal["back_off", "back_off_turn", "unwedge", "retrace"]
RecoveryStatus = Literal["running", "recovered", "escalated", "stuck"]


@dataclass(frozen=True)
class Mission:
    """The phase the mission is in and what it is attempting."""

    frame_index: Ticks
    phase: Phase
    active_plugin: str | None  # the proposal plugin whose candidate the plan filters
    target: str | None  # the place, portal or frontier being attempted
    serving: EpistemicNeed | None  # the need this motion answers, such as a contact probe
    eps: Probability  # the per-decision contact budget for this phase
    creep_speed: Normalized  # the probe speed cap: the filter's always-admissible floor
    # A target given up on at this decision because approaching it did not resolve it: its
    # approach ran out of time, or the body reached it and it stayed open. Memory counts a failed
    # approach. A target dropped for a better one is not abandoned, and a recovery escalation is
    # reported in RecoveryOutcome instead.
    abandoned: str | None = None
    # "arrival" bans that facing. "approach" (timeout, not reached) bans the stand cell.
    abandon_kind: Literal["arrival", "approach"] | None = None


@dataclass(frozen=True)
class RecoveryOutcome:
    """The current or last recovery episode."""

    episode_id: str
    status: RecoveryStatus
    rung: Rung | None
    attempts: int
    blamed: str | None  # the portal or frontier the failed approach is attributed to
    blacklist_until: Ticks | None  # strategy's back-off for it, which memory records in the place graph


ReacquireStatus = Literal["idle", "returning", "approach", "reacquired", "exhausted"]


@dataclass(frozen=True)
class Reacquisition:
    """Homing's dock reacquisition episode, as the phase machine reads it on the next tick.

    ``exhausted`` means the one return to the last ray-registered pose and the one
    different terminal approach after it both ended without a new ray; the mission
    owns what follows. ``reacquired`` counts new age-0 valid rays the episode earned.
    """

    frame_index: Ticks
    status: ReacquireStatus
    reacquired: int = 0
