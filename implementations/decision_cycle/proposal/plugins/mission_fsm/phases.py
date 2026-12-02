"""The mission's phases and the transitions between them, decided from the spatial contract.

Phases follow the navigation spec: cold start, explore (with epistemic
probes and loop closures), recover and safe hold for bad states, then home,
dock and stop. A stuck report ends a failed mission. The machine also picks
the frontier to explore, so memory can attribute what happens next to it.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace

from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier, SpatialContract
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import lower_bound
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Phase, RecoveryOutcome

EXPLORING = frozenset({"explore", "epistemic_probe", "loop_close"})
MOVING = EXPLORING | {"home", "dock"}
IN_CHARGE: dict[Phase, str | None] = {
    "cold_start": None, "explore": "frontier_explorer", "epistemic_probe": "frontier_explorer",
    "loop_close": "frontier_explorer", "recover": "recovery", "safe_hold": "recovery",
    "home": "homing", "dock": "homing", "stop": "homing", "stuck_reported": None,
}


@dataclass(frozen=True)
class MissionConfig:
    eps_explore: float = 0.02
    homing_risk_policy: str = "conservative"
    t_hold_ticks: int = 100
    beta: float = 1.0  # weight of reach uncertainty in a frontier's utility
    c_switch: float = 0.5  # action-seconds charged for leaving the current place
    keep_ratio: float = 0.8  # keep the current target while its utility stays this close to the best
    empty_ticks: int = 3  # ticks with nothing to explore before homing
    idle_ticks: int = 24  # ticks without an active candidate before a safe hold
    stall_after: int = 30  # ticks in a phase before a stall counts against it
    dock_radius: float = 0.6  # action-seconds from place 0 where homing turns into docking
    dock_position: float = 0.15  # action-seconds
    dock_heading: float = 0.35  # radians
    clear_tau: float = 0.3  # action-seconds of clearance ahead that ends a safe hold
    clear_ticks: int = 3
    creep_speed: float = 0.15

    @property
    def eps_home(self) -> float:
        return {"same_as_explore": self.eps_explore, "conservative": self.eps_explore / 10,
                "near_zero": 1e-6}[self.homing_risk_policy]


@dataclass(frozen=True)
class PhaseState:
    phase: Phase = "cold_start"
    resume: Phase = "explore"  # where recover and safe hold return to
    target: str | None = None
    since: int = 0  # the tick the phase was entered
    handled_contact: int = -1  # the latest contact tick already acted on
    handled_episode: str | None = None  # the recovery episode whose outcome was already acted on
    idle: int = 0
    empty: int = 0
    clear: int = 0


def advance(state: PhaseState, contract: SpatialContract, verdict: FilterOutcome | None,
            outcome: RecoveryOutcome | None, config: MissionConfig, tick: int) -> PhaseState:
    if state.phase == "stuck_reported":
        return state
    latest_contact = max((event.tick for event in contract.contact_events), default=state.handled_contact)
    fresh_contact = latest_contact > state.handled_contact
    state = replace(state, handled_contact=max(state.handled_contact, latest_contact))
    stalled = (contract.progress is not None and contract.progress.stuck_suspected
               and tick - state.since >= config.stall_after)
    if state.phase in MOVING and (fresh_contact or stalled):
        return _enter(state, "recover", tick, resume=state.phase)
    if state.phase == "recover":
        return _after_recovery(state, outcome, tick)
    if state.phase in MOVING and verdict is not None and verdict.frame_index == tick - 1:
        if verdict.status == "rejected":
            return _enter(state, "safe_hold", tick, resume=state.phase)
        idle = state.idle + 1 if verdict.status == "no_candidate" else 0
        if idle >= config.idle_ticks:
            return _enter(state, "safe_hold", tick, resume=state.phase)
        state = replace(state, idle=idle)
    if state.phase == "safe_hold":
        return _holding(state, contract, outcome, config, tick)
    return _progress(state, contract, config, tick)


def _progress(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    fix = contract.origin_fix
    if state.phase == "cold_start":
        return _enter(state, "explore", tick) if contract.kinematics is not None and fix is not None else state
    if state.phase in EXPLORING:
        target = choose_target(contract, state.target, config, tick)
        if target is not None:
            return replace(state, target=target, empty=0)
        empty = state.empty + 1
        return _enter(state, "home", tick) if empty >= config.empty_ticks else replace(state, empty=empty)
    if state.phase == "home" and fix is not None and math.hypot(fix.x, fix.z) <= config.dock_radius:
        return _enter(state, "dock", tick)
    if (state.phase == "dock" and fix is not None and math.hypot(fix.x, fix.z) <= config.dock_position
            and abs(fix.heading) <= config.dock_heading):
        return _enter(state, "stop", tick)
    return state


def _after_recovery(state: PhaseState, outcome: RecoveryOutcome | None, tick: int) -> PhaseState:
    if outcome is None or outcome.episode_id == state.handled_episode or outcome.status == "running":
        return state
    handled = replace(state, handled_episode=outcome.episode_id)
    if outcome.status == "recovered":
        return _enter(handled, handled.resume, tick)
    return _enter(handled, "safe_hold" if outcome.status == "escalated" else "stuck_reported", tick)


def _holding(state: PhaseState, contract: SpatialContract, outcome: RecoveryOutcome | None,
             config: MissionConfig, tick: int) -> PhaseState:
    if outcome is not None and outcome.status == "stuck" and outcome.episode_id != state.handled_episode:
        return _enter(replace(state, handled_episode=outcome.episode_id), "stuck_reported", tick)
    clear = state.clear + 1 if lower_bound(contract.envelope, 0.0, 0.0) >= config.clear_tau else 0
    if clear >= config.clear_ticks:
        return _enter(state, state.resume, tick)
    if tick - state.since > config.t_hold_ticks:
        return _enter(state, "stuck_reported", tick)
    return replace(state, clear=clear)


def _enter(state: PhaseState, phase: Phase, tick: int, *, resume: Phase | None = None) -> PhaseState:
    return replace(state, phase=phase, since=tick, idle=0, empty=0, clear=0,
                   resume=state.resume if resume is None else resume)


def utility(frontier: Frontier, current_place: str | None, config: MissionConfig) -> float:
    switch = config.c_switch if frontier.anchor != current_place else 0.0
    return frontier.expected_gain / (frontier.reach_cost + config.beta * frontier.reach_sigma + switch + 0.05)


def choose_target(contract: SpatialContract, current: str | None, config: MissionConfig, tick: int) -> str | None:
    """The open frontier of highest utility, keeping the current one while it stays close."""
    place = contract.graph.current_place
    eligible = [frontier for frontier in contract.graph.frontiers
                if frontier.status == "open" and frontier.blacklist_until <= tick
                and math.isfinite(frontier.reach_cost)]
    if not eligible:
        return None
    best = max(eligible, key=lambda frontier: utility(frontier, place, config))
    kept = next((frontier for frontier in eligible if frontier.frontier_id == current), None)
    if kept is not None and utility(kept, place, config) >= config.keep_ratio * utility(best, place, config):
        return kept.frontier_id
    return best.frontier_id
