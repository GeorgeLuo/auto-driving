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
    body_point, dock_body_goal, lower_bound, occluded, sweep_needs,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.graph_guard import (
    GraphAnchor, GuardView, Pose2, accumulate_graph, consider, fresh_anchor,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import DOCK_RADIUS, FIX_MAX_AGE, dock_fix
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Phase, Reacquisition, RecoveryOutcome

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
    dt_s: float = 0.0  # seconds since the previous decision, from contract timestamps
    prev_stamp_ms: int = 0
    guard: GraphAnchor | None = None  # ray anchor for a graph-pose stop, this dock visit
    guard_view: GuardView | None = None  # last graph tick the stop guard considered
    surveyed: tuple[SurveyRecord, ...] = ()  # the evidence each survey of this approach was entered on

    def risk_eps(self, config: MissionConfig) -> float:
        """Keep the same clearance quantile through recovery, safe hold and resumption."""
        phase = self.resume if self.phase in ("recover", "safe_hold") else self.phase
        return config.eps_home if phase in ("home", "dock", "stop") else config.eps_explore


def advance(state: PhaseState, contract: SpatialContract, verdict: FilterOutcome | None,
            outcome: RecoveryOutcome | None, config: MissionConfig, *, tick: int,
            reacquire: Reacquisition | None = None) -> PhaseState:
    # guard_view is only the graph tick considered this decision. A later tick must not replay it.
    if state.phase == "stuck_reported":
        return replace(state, guard_view=None) if state.guard_view is not None else state
    dt_s = 0.0
    if state.prev_stamp_ms and contract.timestamp_ms > state.prev_stamp_ms:
        dt_s = (contract.timestamp_ms - state.prev_stamp_ms) / 1000.0
    state = replace(state, prev_stamp_ms=contract.timestamp_ms, dt_s=dt_s, guard_view=None)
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
        advanced = _moving(state, contract, _filter_status(verdict, tick), config, tick)
    else:
        advanced = _progress(state, contract, config, tick)
    if _escape_exhausted(state, advanced, reacquire, tick):
        return _enter(advanced, "recover", tick, resume="home")
    return advanced


def _escape_exhausted(state: PhaseState, advanced: PhaseState, reacquire: Reacquisition | None, tick: int) -> bool:
    """Recover once homing has spent its one return and one different approach.

    Only a report from the immediately preceding decision counts. A transition decided
    this tick by the existing step (a stop, a filter hold, a stall escape) stands.
    """
    reported = reacquire is not None and reacquire.status == "exhausted" and reacquire.frame_index == tick - 1
    return reported and state.phase in ("home", "dock") and advanced.phase == state.phase


def _resume_phase(phase: Phase) -> Phase:
    return "explore" if phase == "epistemic_probe" else phase


def _moving(state: PhaseState, contract: SpatialContract, status: FilterStatus,
            config: MissionConfig, tick: int) -> PhaseState:
    if status == "rejected":
        return _enter(state, "safe_hold", tick, resume=_resume_phase(state.phase))
    if state.phase == "dock" and dock_fix(contract.origin_fix, config.fix_max_age) is None:
        # A missing ray is not a stall. Graph fallback still drives, in _progress.
        return _progress(state, contract, config, tick)
    stalled = (contract.progress is not None and contract.progress.stuck_suspected
               and tick - state.since >= config.stall_after)
    need = survey_need(state, contract)
    if _repeats_a_survey(state, contract, need):
        # A survey already ran on this evidence for this approach. Entering it again would
        # restart the stall and idle windows, so the stall or recovery path must run instead.
        need = None
    if stalled:
        if need is not None:
            # A budgeted survey can open an arc before an escape is needed.
            if state.phase in EXPLORING:
                return _enter_survey(state, contract, need, tick, resume=state.phase)
            return _enter(state, "safe_hold", tick, resume=state.phase)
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
    if state.phase == "dock":
        return _dock_tick(state, contract, config, tick)
    return _home_tick(state, contract, config, tick)


def _home_tick(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    """Enter dock only on a fresh ray registration inside the dock radius, with a clear sightline."""
    fix = dock_fix(contract.origin_fix, config.fix_max_age)
    if fix is None or math.hypot(fix.x, fix.z) > config.dock_radius:
        return state
    z_score = NormalDist().inv_cdf(1.0 - config.eps_home)
    heading = None if contract.envelope_pose is None else contract.envelope_pose.heading
    if occluded(contract.envelope, dock_body_goal(fix, heading), z_score, slack=0.03):
        return state
    return _reset_anchor(_clear_dock(_enter(state, "dock", tick)), contract)


def _dock_tick(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    """Stay in dock out to dock_radius + dock_position. Stop on a fresh ray, or a guarded graph pose."""
    estimate = contract.origin_fix
    limit = config.dock_radius + config.dock_position
    if estimate is None or not estimate.valid or math.hypot(estimate.x, estimate.z) > limit:
        return _enter(state, "home", tick)
    fresh = dock_fix(estimate, config.fix_max_age)
    if fresh is not None and math.hypot(fresh.x, fresh.z) <= config.dock_radius:
        state = _reset_anchor(state, contract)
    elif estimate.source == "graph" and state.guard is not None:
        graph = Pose2(estimate.x, estimate.z, estimate.heading)
        state = replace(state, guard=accumulate_graph(state.guard, graph))
    else:
        state = replace(state, guard_view=None)
    if fresh is not None and _in_stop_box(fresh.x, fresh.z, fresh.heading, config):
        return _enter(state, "stop", tick)
    if fresh is not None or estimate.source != "graph" or state.guard is None or contract.kinematics is None:
        return state
    slip = 1.0 - contract.kinematics.slip_health
    envelope = _envelope_pose(contract)
    view = consider(state.guard, Pose2(estimate.x, estimate.z, estimate.heading), envelope, slip)
    in_box = view.d <= config.dock_position and view.abs_h <= config.dock_heading
    # The stop box is the geometric gate. guard_pass is the grade headroom on B_pos / B_hdg.
    if in_box and view.guard_pass:
        stopped = _enter(state, "stop", tick)
        return replace(stopped, guard_view=replace(view, stopped=True))
    return replace(state, guard_view=view)


def _in_stop_box(x: float, z: float, heading: float, config: MissionConfig) -> bool:
    return math.hypot(x, z) <= config.dock_position and abs(math.remainder(heading, math.tau)) <= config.dock_heading


def _envelope_pose(contract: SpatialContract) -> Pose2 | None:
    pose = contract.envelope_pose
    if pose is None:
        return None
    return Pose2(pose.x, pose.z, pose.heading)


def _reset_anchor(state: PhaseState, contract: SpatialContract) -> PhaseState:
    fix = contract.origin_fix
    if fix is None:
        return state
    return replace(state, guard=fresh_anchor(fix.x, fix.z, fix.heading, _envelope_pose(contract)), guard_view=None)


def _explore(state: PhaseState, contract: SpatialContract, config: MissionConfig, tick: int) -> PhaseState:
    if state.phase == "epistemic_probe" and (survey_need(state, contract) is None or tick - state.since >= 6):
        state = _enter(state, "explore", tick)
    # Arrival and the approach budget are checked before any survey, so an expired or
    # reached target is set aside on this tick rather than surveyed for.
    state = _note_arrival(state, contract, config, tick)
    need = _idle_survey(state, contract)
    if need is not None:
        return _enter_survey(state, contract, need, tick)
    resting, given_up = _waiting(state, config, tick)
    target = choose_target(contract, state.target, config, tick, resting=resting, given_up=given_up)
    if target is not None and target != state.target:
        chosen = next(item for item in contract.graph.frontiers if item.frontier_id == target)
        budget = tick + config.approach_ticks + round(config.approach_per_reach * chosen.reach_cost)
        return replace(state, target=target, target_budget=budget, empty=0, surveyed=())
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


@dataclass(frozen=True)
class SurveyRecord:
    """The evidence one survey of the current approach was entered on."""

    key: tuple[object, ...]  # the target's published view, the request and the open set
    clearance: tuple[float, float] | None  # (tau, sigma) of the envelope at the requested bearing


def _survey_evidence(state: PhaseState, contract: SpatialContract, need: EpistemicNeed) -> SurveyRecord:
    """What a survey request rests on: the target's published view, the request, the open set and the
    clearance the survey would look into.

    Memory republishes the view and the open set when observations change them. Clearance at the
    requested bearing changes when the body moves or the map in that direction changes, without any
    republished view, so it is kept beside them.
    """
    frontier = next((item for item in contract.graph.frontiers if item.frontier_id == state.target), None)
    view = None if frontier is None else (frontier.frontier_id, frontier.x, frontier.z, frontier.facing,
                                          frontier.expected_gain, frontier.anchor)
    opened = tuple(sorted(item.frontier_id for item in contract.graph.frontiers if item.status == "open"))
    return SurveyRecord((view, need.axis, need.excitation, need.bearing, opened),
                        _clearance_at(contract, need.bearing))


def _clearance_at(contract: SpatialContract, bearing: float) -> tuple[float, float] | None:
    envelope = contract.envelope
    if not envelope.bearings:
        return None
    index = min(range(len(envelope.bearings)),
                key=lambda k: abs(math.remainder(envelope.bearings[k] - bearing, math.tau)))
    return envelope.tau[index], envelope.sigma[index]


def _same_evidence(seen: SurveyRecord, now: SurveyRecord) -> bool:
    """Equal request and view, and clearance within the larger of the two calibrated sigmas."""
    if seen.key != now.key:
        return False
    if seen.clearance is None or now.clearance is None:
        return seen.clearance == now.clearance
    (tau_seen, sigma_seen), (tau_now, sigma_now) = seen.clearance, now.clearance
    return abs(tau_now - tau_seen) <= max(sigma_seen, sigma_now)


def _repeats_a_survey(state: PhaseState, contract: SpatialContract, need: EpistemicNeed | None) -> bool:
    """A moving explore or loop-close step whose survey request was already served on this evidence."""
    if need is None:
        return False
    if state.phase not in ("explore", "loop_close"):
        return False
    return _served(state, contract, need)


def _idle_survey(state: PhaseState, contract: SpatialContract) -> EpistemicNeed | None:
    """The survey an idle explore on a kept target should enter, unless it was served on this evidence."""
    if state.phase != "explore" or state.idle == 0 or state.abandoned is not None:
        return None
    need = survey_need(state, contract)
    if need is None or _served(state, contract, need):
        return None
    return need


def _served(state: PhaseState, contract: SpatialContract, need: EpistemicNeed) -> bool:
    if state.target is None:
        return False
    now = _survey_evidence(state, contract, need)
    return any(_same_evidence(seen, now) for seen in state.surveyed)


def _enter_survey(state: PhaseState, contract: SpatialContract, need: EpistemicNeed, tick: int, *,
                  resume: Phase | None = None) -> PhaseState:
    evidence = _survey_evidence(state, contract, need)
    surveyed = replace(state, surveyed=(*state.surveyed, evidence) if state.target is not None else ())
    return _enter(surveyed, "epistemic_probe", tick, resume=resume)


def _defer_target(state: PhaseState, config: MissionConfig, tick: int) -> PhaseState:
    assert state.target is not None
    prior = next((count for frontier_id, count, _ in state.reached if frontier_id == state.target), 0)
    times = min(config.max_arrivals, prior + 1)
    others = tuple(entry for entry in state.reached if entry[0] != state.target)
    return replace(state, target=None, surveyed=(), reached=(*others, (state.target, times,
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


def _clear_dock(state: PhaseState) -> PhaseState:
    return replace(state, guard=None, guard_view=None)


def _enter(state: PhaseState, phase: Phase, tick: int, *, resume: Phase | None = None) -> PhaseState:
    entered = replace(state, phase=phase, since=tick, idle=0, empty=0, clear=0,
                      resume=state.resume if resume is None else resume)
    # A phase change drops the graph-stop anchor. Dock entry sets a new one. The dock leg is homing's.
    return entered if phase == "dock" else _clear_dock(entered)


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
