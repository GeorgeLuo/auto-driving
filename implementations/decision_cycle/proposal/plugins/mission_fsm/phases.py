"""The mission's phases and the transitions between them, decided from the spatial contract.

Phases follow the navigation spec: cold start, explore (with epistemic
probes and loop closures), recover and safe hold for bad states, then home,
dock and stop. A stuck report ends a failed mission. The machine also picks
the frontier to explore, so memory can attribute what happens next to it.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from statistics import NormalDist

from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed, Frontier, SpatialContract
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome, FilterStatus
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    body_point, lower_bound, occluded, sweep_needs,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import DOCK_RADIUS, FIX_MAX_AGE, dock_fix
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Phase, RecoveryOutcome

EXPLORING = frozenset({"explore", "epistemic_probe", "loop_close"})
MOVING = EXPLORING | {"home", "dock"}
IN_CHARGE: dict[Phase, str | None] = {
    "cold_start": "frontier_explorer", "explore": "frontier_explorer", "epistemic_probe": "frontier_explorer",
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
    idle_ticks: int = 4  # ticks without an active candidate before recovery
    stall_after: int = 30  # ticks in a phase before a stall counts against it
    dock_radius: float = DOCK_RADIUS
    fix_max_age: int = FIX_MAX_AGE
    dock_position: float = 0.15  # action-seconds
    dock_heading: float = 0.35  # radians
    clear_tau: float = 0.18  # room to resume normal planning after a safe-hold sweep
    clear_ticks: int = 3
    creep_speed: float = 0.15
    arrived: float = 0.1  # action-seconds from a frontier's point that count as having reached it
    arrived_heading: float = 0.6  # radians from its facing, inside the camera's half field of view
    approach_ticks: int = 40  # ticks allowed for an approach, plus approach_per_reach per action-second of reach
    approach_per_reach: float = 60.0
    revisit_ticks: int = 60  # ticks a reached frontier that is still open waits before it is chosen again
    max_arrivals: int = 3  # attempts before retrying a frontier only when alternatives run out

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
    reached: tuple[tuple[str, int, int], ...] = ()  # frontier, times reached while still open, tick it waits until
    target_budget: int = 0  # the tick by which it should have been reached
    abandoned: str | None = None  # this tick's failed approach
    abandon_kind: str | None = None  # "arrival" if the viewpoint was reached, else "approach"

    def risk_eps(self, config: MissionConfig) -> float:
        """Keep the same clearance quantile through recovery, safe hold and resumption."""
        phase = self.resume if self.phase in ("recover", "safe_hold") else self.phase
        return config.eps_home if phase in ("home", "dock", "stop") else config.eps_explore


def advance(state: PhaseState, contract: SpatialContract, verdict: FilterOutcome | None,
            outcome: RecoveryOutcome | None, config: MissionConfig, *, tick: int) -> PhaseState:
    if state.phase == "stuck_reported":
        return state
    latest_contact = max((event.tick for event in contract.contact_events), default=state.handled_contact)
    fresh_contact = latest_contact > state.handled_contact
    state = replace(state, handled_contact=max(state.handled_contact, latest_contact),
                    abandoned=None, abandon_kind=None)
    if fresh_contact and (state.phase in MOVING or state.phase == "cold_start"):
        return _enter(state, "recover", tick, resume=_resume_phase(state.phase))
    if state.phase == "recover":
        return _after_recovery(state, contract, outcome, config, tick)
    if state.phase == "safe_hold":
        return _holding(state, contract, outcome, config, tick)
    if state.phase in MOVING:
        return _moving(state, contract, _filter_status(verdict, tick), config, tick)
    return _progress(state, contract, config, tick)


def _resume_phase(phase: Phase) -> Phase:
    return "explore" if phase == "epistemic_probe" else phase


def _moving(state: PhaseState, contract: SpatialContract, status: FilterStatus,
            config: MissionConfig, tick: int) -> PhaseState:
    if status == "rejected":
        return _enter(state, "safe_hold", tick, resume=_resume_phase(state.phase))
    if state.phase == "dock" and dock_fix(contract.origin_fix, config.fix_max_age) is None:
        # Homing deliberately idles while registration is unavailable.
        return _progress(state, contract, config, tick)
    stalled = (contract.progress is not None and contract.progress.stuck_suspected
               and tick - state.since >= config.stall_after)
    need = survey_need(state, contract)
    if stalled:
        if need is not None:
            # A budgeted survey can open an arc before an escape is needed.
            phase = "epistemic_probe" if state.phase in EXPLORING else "safe_hold"
            return _enter(state, phase, tick, resume=state.phase)
        if state.phase in EXPLORING:
            # The allowed window without progress has expired. Attribute the
            # failure after recovery, whose escalation has its own signal.
            state = replace(state, target_budget=min(state.target_budget, tick - 1))
        return _enter(state, "recover", tick, resume=_resume_phase(state.phase))
    idle = state.idle + 1 if status == "no_candidate" else 0
    if idle >= config.idle_ticks and need is None:
        return _enter(state, "recover", tick, resume=_resume_phase(state.phase))
    return _progress(replace(state, idle=idle), contract, config, tick)


def _filter_status(verdict: FilterOutcome | None, tick: int) -> FilterStatus:
    """Only a verdict from the immediately preceding decision can authorize continued motion."""
    return "rejected" if verdict is None or verdict.frame_index != tick - 1 else verdict.status


def _progress(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    fix = contract.origin_fix
    if state.phase == "cold_start":
        if survey_need(state, contract) is not None and not sweep_clear(contract, config):
            return state
        return _enter(state, "explore", tick) if contract.kinematics is not None and fix is not None else state
    if state.phase in EXPLORING:
        return _explore(state, contract, config, tick)
    if state.phase in ("home", "dock"):
        # A new view on the return leg can open a previously unreachable
        # frontier. Finish exploring before committing to a stop.
        if choose_target(contract, None, config, tick) is not None:
            return _explore(_enter(state, "explore", tick), contract, config, tick)
        return _dock_or_stop(state, contract, config, tick)
    return state


def _dock_or_stop(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    estimate = contract.origin_fix
    fix = dock_fix(estimate, config.fix_max_age)
    if fix is None:
        if state.phase == "dock" and estimate is not None and estimate.valid and estimate.source == "graph":
            # A valid graph fix lets homing recover from persistent loss of
            # overlap, even inside the dock radius.
            if estimate.age > config.fix_max_age or math.hypot(estimate.x, estimate.z) > config.dock_radius:
                return _enter(state, "home", tick)
        return state
    distance = math.hypot(fix.x, fix.z)
    if state.phase == "home" and distance <= config.dock_radius:
        z_score = NormalDist().inv_cdf(1.0 - config.eps_home)
        if not occluded(contract.envelope, body_point(fix, 0.0, 0.0), z_score, slack=0.03):
            return _enter(state, "dock", tick)
    if state.phase == "dock" and distance <= config.dock_position and abs(fix.heading) <= config.dock_heading:
        return _enter(state, "stop", tick)
    return state


def _explore(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    if state.phase == "epistemic_probe" and (survey_need(state, contract) is None or tick - state.since >= 6):
        state = _enter(state, "explore", tick)
    elif state.phase == "explore" and state.idle and survey_need(state, contract) is not None:
        return _enter(state, "epistemic_probe", tick)
    state = _note_arrival(state, contract, config, tick)
    resting, given_up = _waiting(state, config, tick)
    target = choose_target(contract, state.target, config, tick, resting=resting, given_up=given_up)
    if target is not None and target != state.target:
        chosen = next(item for item in contract.graph.frontiers if item.frontier_id == target)
        budget = tick + config.approach_ticks + round(config.approach_per_reach * chosen.reach_cost)
        return replace(state, target=target, target_budget=budget, empty=0)
    if target is not None:
        return replace(state, empty=0)
    state = replace(state, target=None, empty=state.empty + 1)
    return _enter(state, "home", tick) if state.empty >= config.empty_ticks else state


def _note_arrival(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    """Set aside a frontier still open once reached, or not reached within its approach budget.

    Reached means standing at its point within the camera's half field of view
    of its facing. A set-aside frontier waits, doubling each time, before it can
    be chosen again.
    """
    fix = contract.origin_fix
    frontier = next((item for item in contract.graph.frontiers if item.frontier_id == state.target), None)
    if frontier is None or frontier.status != "open":
        return state
    reached = (fix is not None and math.hypot(frontier.x - fix.x, frontier.z - fix.z) <= config.arrived
               and abs(math.remainder(frontier.facing - fix.heading, math.tau)) <= config.arrived_heading)
    if not reached and tick <= state.target_budget:
        return state
    # Arrival bans one facing. A timeout has not arrived, so memory bans the stand cell.
    return replace(_defer_target(state, config, tick), abandoned=frontier.frontier_id,
                   abandon_kind="arrival" if reached else "approach")


def _defer_target(state: PhaseState, config: MissionConfig, tick: int) -> PhaseState:
    assert state.target is not None
    prior = next((count for frontier_id, count, _ in state.reached if frontier_id == state.target), 0)
    times = min(config.max_arrivals, prior + 1)
    others = tuple(entry for entry in state.reached if entry[0] != state.target)
    return replace(state, target=None, reached=(*others, (state.target, times,
                                                          tick + config.revisit_ticks * 2 ** (times - 1))))


def _waiting(state: PhaseState, config: MissionConfig, tick: int) -> tuple[frozenset[str], frozenset[str]]:
    """Frontiers temporarily set aside, and those saved for last after repeated attempts."""
    resting = frozenset(frontier_id for frontier_id, _, until in state.reached if until > tick)
    given_up = frozenset(frontier_id for frontier_id, times, _ in state.reached if times >= config.max_arrivals)
    return resting, given_up


def _after_recovery(state: PhaseState, contract: SpatialContract, outcome: RecoveryOutcome | None,
                    config: MissionConfig, tick: int) -> PhaseState:
    if outcome is None or outcome.episode_id == state.handled_episode or outcome.status == "running":
        return state
    handled = replace(state, handled_episode=outcome.episode_id)
    if outcome.status == "recovered":
        return _resume(handled, contract, config, tick)
    if outcome.status == "escalated" and state.target is not None:
        handled = _defer_target(handled, config, tick)
    return _enter(handled, "safe_hold" if outcome.status == "escalated" else "stuck_reported", tick)


def survey_need(state: PhaseState, contract: SpatialContract) -> EpistemicNeed | None:
    """Prefer a survey in the direction of the navigation goal when both ends can move."""
    needs = sweep_needs(contract)
    fix = contract.origin_fix
    if fix is None or not fix.valid or contract.kinematics is None:
        return None
    if not needs or contract.risk is None or contract.risk.probe_rate >= (
        contract.risk.rate_budget * contract.risk.probe_allowance
    ):
        return None
    frontier = next((item for item in contract.graph.frontiers if item.frontier_id == state.target), None)
    if state.phase == "cold_start":
        return needs[0]
    if frontier is None and state.phase not in ("home", "dock"):
        return needs[0]
    goal = (0.0, 0.0) if frontier is None else (frontier.x, frontier.z)
    x, y = body_point(fix, *goal)
    aim = math.atan2(y, x)
    return min(needs, key=lambda need: abs(math.remainder(need.bearing - aim, math.tau)))


def sweep_clear(contract: SpatialContract, config: MissionConfig) -> bool:
    """Once a forward arc fits, ordinary exploration can take over the survey."""
    return lower_bound(contract.envelope, 0.0, NormalDist().inv_cdf(1.0 - config.eps_explore)) >= 0.10


def _holding(state: PhaseState, contract: SpatialContract, outcome: RecoveryOutcome | None,
             config: MissionConfig, tick: int) -> PhaseState:
    if outcome is not None and outcome.status == "stuck" and outcome.episode_id != state.handled_episode:
        return _enter(replace(state, handled_episode=outcome.episode_id), "stuck_reported", tick)
    z_score = NormalDist().inv_cdf(1.0 - state.risk_eps(config))
    room = max(lower_bound(contract.envelope, bearing, z_score) for bearing in (0.0, math.pi))
    clear = state.clear + 1 if room >= config.clear_tau else 0
    if clear >= config.clear_ticks:
        return _resume(state, contract, config, tick)
    if tick - state.since > config.t_hold_ticks:
        return _enter(state, "stuck_reported", tick)
    return replace(state, clear=clear)


def _resume(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    """Return to the interrupted phase. Exploring chooses its target at once, since an escalation set the last
    one aside and an idle explore would otherwise go straight back to probing."""
    resumed = _enter(state, state.resume, tick)
    return _explore(resumed, contract, config, tick) if resumed.phase in EXPLORING else resumed


def _enter(state: PhaseState, phase: Phase, tick: int, *, resume: Phase | None = None) -> PhaseState:
    return replace(state, phase=phase, since=tick, idle=0, empty=0, clear=0,
                   resume=state.resume if resume is None else resume)


def utility(frontier: Frontier, current_place: str | None, config: MissionConfig) -> float:
    switch = config.c_switch if frontier.anchor != current_place else 0.0
    return frontier.expected_gain / (frontier.reach_cost + config.beta * frontier.reach_sigma + switch + 0.05)


def choose_target(contract: SpatialContract, current: str | None, config: MissionConfig, tick: int, *,
                  resting: frozenset[str] = frozenset(), given_up: frozenset[str] = frozenset()) -> str | None:
    """The open frontier of highest utility, keeping the current one while it stays close.

    Frontiers set aside for now, by the mission or by a recovery blacklist, are
    chosen only when no other open frontier is left: a frontier leaves the open
    set only through memory, and the mission goes home only once it has.
    """
    place = contract.graph.current_place
    open_frontiers = [frontier for frontier in contract.graph.frontiers
                      if frontier.status == "open" and math.isfinite(frontier.reach_cost)]
    retryable = [frontier for frontier in open_frontiers if frontier.frontier_id not in given_up]
    ready = [frontier for frontier in retryable
             if frontier.blacklist_until <= tick and frontier.frontier_id not in resting]
    eligible = ready or retryable or open_frontiers
    if not eligible:
        return None
    best = max(eligible, key=lambda frontier: utility(frontier, place, config))
    kept = next((frontier for frontier in eligible if frontier.frontier_id == current), None)
    if kept is not None and utility(kept, place, config) >= config.keep_ratio * utility(best, place, config):
        return kept.frontier_id
    return best.frontier_id
