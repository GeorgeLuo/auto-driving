"""Homing: routes back to place 0, docks on the origin fix, and stops.

Home follows the cheapest route over traversed portals, one place at a time.
Dock drives onto the origin arriving at its heading, since a car-like body
cannot turn in place to fix its heading afterwards. Stop holds zero
throttle; the mission confirms the stop.
"""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import dataclass, replace
from statistics import NormalDist

from autonomy.decision_cycle.action_identifiers import proposal_id_for
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix, SpatialContract
from implementations.decision_cycle.proposal.plugins.homing.ledger import (
    CREDITED, LEDGER_KEY, NO_STAGE, DockLedger, credit, prior_application,
)
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, PhaseState
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Capture,
    Driving,
    MARGIN,
    MIN_TRAVEL,
    body_point,
    commit_dwell_ticks,
    dock_body_goal,
    dock_drive,
    drive_toward,
    lower_bound,
    moving_direction,
    occluded,
    open_bearing,
    STEP,
    StopBox,
    sweep_command,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.graph_guard import (
    RAY_HEADING_GATE, RAY_POSITION_GATE, exhausted,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, REACQUIRE
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Reacquisition
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import (
    DOCK_RADIUS, FIX_MAX_AGE, WAYPOINT_REACHED, dock_drive_fix, route, route_waypoint,
)

# Homing cannot write proposal.mission_fsm.state. The leg lives here, which this plugin owns.
DOCK_KEY = "proposal.homing.dock_commit"
HOME_KEY = "proposal.homing.home_hold"
REACQUIRE_KEY = "proposal.homing.reacquire"
# The dock proposal staged last decision, confirmed only when its application is credited.
PENDING_KEY = "proposal.homing.pending"
# Phases the reacquisition episode survives: the return leg, dock, and the recovery that interrupts them.
LATCHED = ("home", "dock", "recover", "safe_hold")
# The reacquisition status published for each episode stage (others publish "idle"), and the stage after it.
PUBLISHED = {"returning": "returning", "approach": "approach", "exhausted": "exhausted"}
AFTER_PUBLISH = {"exhausted": "spent"}
# Live distance an in-box continuation must gain each decision, so it cannot creep indefinitely.
CONTINUATION_PROGRESS = STEP / 10.0


@dataclass(frozen=True)
class DockCommit:
    """The dock leg in force, its travel, and its registration offset from odometry."""

    direction: int = 0
    tick: int = 0
    travel: float = 0.0
    x: float | None = None
    z: float | None = None
    ox: float | None = None
    oz: float | None = None
    oh: float | None = None
    leg: Capture | None = None  # the terminal leg planned this tick: first-leg length and terminal pose
    leg_from: float = 0.0  # ``travel`` when the setup leg in ``leg`` began
    near: float | None = None  # live distance to the origin while an in-box continuation is driven


@dataclass(frozen=True)
class DockPlan:
    """A side-effect-free dock calculation: the command, the commit it would stage, and whether a leg was found."""

    command: ProposedVehicleCommand | None
    commit: DockCommit
    leg_found: bool


@dataclass(frozen=True)
class Episode:
    """The last ray-registered pose near the origin, and the one reacquisition attempt from it.

    ``stage``: idle; returning to ``anchor``; approach, one different terminal approach
    after arriving; spent, after exhaustion was reported, until a new ray.
    """

    anchor: OriginFix | None = None  # origin fix of the last age-0 valid ray inside the dock entry radius
    envelope: OriginFix | None = None  # the envelope pose recorded with it
    stage: str = "idle"
    tried: int = 0  # dock direction in force when the graph-only approach found no capture
    approach: int = 0  # direction of the one different approach, once committed
    reacquired: int = 0  # new age-0 valid rays reached while returning or approaching


@dataclass(frozen=True)
class Pending:
    """A dock proposal's staged changes: confirmed once its own applied publication is credited.

    ``consumed`` is the identity credited last, so a publication cannot be credited twice.
    """

    proposal_id: str | None = None
    tick: int = 0
    direction: int = 0
    commit: DockCommit | None = None
    episode: Episode | None = None  # the different approach this proposal commits, if any
    consumed: str | None = None


@dataclass(frozen=True)
class HomeHold:
    place_id: str | None = None
    advancing: bool = False


class Homing:
    plugin_id = "homing"

    def __init__(
        self, *, dock_cruise: float = 0.4, fix_max_age: int = FIX_MAX_AGE, dock_radius: float = DOCK_RADIUS,
        dock_position: float = MissionConfig.dock_position, dock_heading: float = MissionConfig.dock_heading,
        **driving: float,
    ) -> None:
        self.fix_max_age = fix_max_age
        self.dock_radius = dock_radius
        # The mission's stop box and dock exit radius (phases._in_stop_box, phases._dock_tick).
        self.stop_box = StopBox(position=dock_position, heading=dock_heading, limit=dock_radius + dock_position)
        self.driving = Driving(**driving)  # pyright: ignore[reportArgumentType]
        self.docking = Driving(  # pyright: ignore[reportArgumentType]
            **{"position_tolerance": 0.14, "min_throttle": 0.15, **driving,
               "cruise": dock_cruise, "reverse_cruise": dock_cruise},
        )

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        shared = context.shared_memory
        if shared is None:
            return inactive(self.plugin_id, context, "not in charge")
        contract, mission = SEAM.read(shared), MISSION.read(shared)
        _drop_stale_state(shared, None if mission is None else mission.phase)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        if mission.phase == "stop":
            return drive(self.plugin_id, context, ProposedVehicleCommand(steering=0.0, throttle=0.0), "stop",
                         confidence=0.9)
        outcome = _reconcile(context)
        episode = self._note_ray(shared, contract)
        if mission.phase == "dock":
            if dock_drive_fix(contract.origin_fix, self.fix_max_age) is None:
                return inactive(self.plugin_id, context, "waiting for origin registration")
            command, goal, reason, driving_contract, episode = self._dock_phase(
                context, contract, mission, episode, outcome)
        else:
            driving_contract = contract
            command, goal, reason = self._home(context, contract, mission.eps, track=mission.phase == "home")
            _, dt = _commit(shared)
            if mission.phase == "home" and self._graph_only(contract, dt, self.dock_radius):
                command, reason, episode, _ = self._reacquire(context, contract, mission.eps, episode,
                                                              commit=None, command=command, reason=reason)
        self._publish(shared, context.frame_index, episode)
        if command is None and mission.serving is not None:
            command = sweep_command(driving_contract, mission.serving, goal=goal, creep=mission.creep_speed)
            reason = "near-field sweep"
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {reason}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {reason}", confidence=0.9)

    def _dock_phase(self, context: DecisionFrameContext, contract: SpatialContract, mission, episode: Episode,
                    outcome: str):
        """The committed dock leg on the origin fix, or the reacquisition attempt when it is graph-only.

        Every candidate is planned without side effects; only the selected proposal's commit is staged,
        and it is confirmed next decision only when its own application is credited (``_reconcile``).
        The different approach it commits is staged with it; exhaustion is a recovery limit and is
        never deferred.
        """
        measurement = dock_drive_fix(contract.origin_fix, self.fix_max_age)
        assert measurement is not None
        commit, dt = _commit(_memory(context))
        reference, commit = _dock_reference(measurement, contract.envelope_pose, commit)
        # The envelope lives in state.pose's body frame. Pre-rotate the origin into that
        # frame and hand dock_drive an identity fix so it does not rotate again.
        envelope_heading = None if contract.envelope_pose is None else contract.envelope_pose.heading
        goal = dock_body_goal(reference, envelope_heading)
        driving_contract = replace(contract, origin_fix=OriginFix(
            0.0, 0.0, 0.0, measurement.covariance, measurement.source, measurement.age, measurement.valid,
        ))
        live = (dock_body_goal(measurement, envelope_heading), -measurement.heading)

        def plan(start: DockCommit) -> DockPlan:
            return self._dock(context, driving_contract, goal, -reference.heading, commit=start, dt=dt,
                              travel_pose=contract.envelope_pose or measurement, measurement=measurement, live=live)

        ordinary = plan(commit)
        command, reason, selected, staged = self._select(context, contract, mission.eps, episode, commit=commit,
                                                         ordinary=ordinary, plan=plan, dt=dt)
        episode = _stage(context, staged, command, confirmed=episode, selected=selected)
        _memory(context)[LEDGER_KEY] = DockLedger.of(
            context, reason=reason, measurement=measurement, box=self.stop_box,
            ordinary=(ordinary.command, ordinary.commit.leg, ordinary.leg_found), staged=staged, command=command,
            graph_only=self._graph_only(contract, dt, self.stop_box.limit),
            exhausted=_anchor_exhausted(_memory(context)), outcome=outcome)
        return command, goal, reason, driving_contract, episode

    def _select(self, context: DecisionFrameContext, contract: SpatialContract, eps: float, episode: Episode, *,
                commit: DockCommit, ordinary: DockPlan, plan: Callable[[DockCommit], DockPlan], dt: float,
                ) -> tuple[ProposedVehicleCommand | None, str, Episode, DockCommit]:
        """The selected dock command and the one commit staged for it."""
        shared = _memory(context)
        exhausted_anchor = _anchor_exhausted(shared)
        if not (self._graph_only(contract, dt, self.stop_box.limit) and (not ordinary.leg_found or exhausted_anchor)):
            return ordinary.command, "origin", episode, replace(ordinary.commit, near=None)
        measurement = contract.origin_fix
        assert measurement is not None
        # The last executed direction is searched on the live pose even when the ordinary choice turns away.
        held = ordinary if _drives(ordinary.command, commit.direction) else plan(replace(commit, tick=context.frame_index))
        near = self._continuation(measurement, commit, held, exhausted=exhausted_anchor)
        if near is not None:
            return held.command, "in-box continuation", episode, replace(held.commit, near=near)

        def fresh(direction: int) -> DockPlan:
            return plan(replace(commit, direction=direction, tick=context.frame_index, travel=0.0, x=None, z=None,
                                leg=None, leg_from=0.0))

        command, reason, episode, staged = self._graph_fallback(
            context, contract, eps, episode, commit=commit, ordinary=ordinary, reason="origin", plan=fresh)
        return command, reason, episode, replace(staged, near=None)

    def _continuation(self, measurement: OriginFix, commit: DockCommit, ordinary: DockPlan, *,
                      exhausted: bool) -> float | None:
        """The live distance when a graph-only dock inside the nominal stop box keeps its inward approach.

        The terminal planner plans nothing once the body is in the box, while the mission still needs
        live stop evidence. The ordinary command is kept only while it drives the last executed
        direction and the live distance to the origin keeps falling, so it ends on blockage, lost
        progress or passing the origin; an exhausted anchor only finishes a continuation in progress.
        Only the mission stops.
        """
        distance = math.hypot(measurement.x, measurement.z)
        in_box = (distance <= self.stop_box.position
                  and abs(math.remainder(measurement.heading, math.tau)) <= self.stop_box.heading)
        same_direction = _drives(ordinary.command, commit.direction)
        inward = body_point(measurement, 0.0, 0.0)[0] * commit.direction > 0.0
        if not (in_box and same_direction and inward):
            return None  # outside the box, blocked, another direction, or the origin is not ahead of the motion
        if commit.near is None:
            return None if exhausted else distance
        return distance if distance <= commit.near - CONTINUATION_PROGRESS else None

    def _graph_fallback(self, context: DecisionFrameContext, contract: SpatialContract, eps: float, episode: Episode,
                        *, commit: DockCommit, ordinary: DockPlan, reason: str,
                        plan: Callable[[int], DockPlan]) -> tuple[ProposedVehicleCommand | None, str, Episode, DockCommit]:
        """``_reacquire`` on a graph-only dock, and the commit to stage for the command it selects.

        A dock leg it displaces is not left committed: a discarded proposal stages nothing.
        """
        chosen, reason, episode, proposal = self._reacquire(
            context, contract, eps, episode, commit=commit, command=ordinary.command, reason=reason, plan=plan)
        if chosen is ordinary.command:
            return chosen, reason, episode, ordinary.commit
        if proposal is not None:
            return chosen, reason, episode, proposal
        return chosen, reason, episode, DockCommit(tick=context.frame_index)

    def _note_ray(self, shared: SharedMemory, contract: SpatialContract) -> Episode:
        """Record an age-0 valid ray inside the dock entry radius. One reached mid-attempt is a reacquisition."""
        held = shared.get(REACQUIRE_KEY)
        episode = held if isinstance(held, Episode) else Episode()
        fix = contract.origin_fix
        if (fix is not None and fix.valid and fix.source == "ray_registration" and fix.age == 0
                and math.hypot(fix.x, fix.z) <= self.dock_radius):
            gained = 1 if episode.stage in ("returning", "approach") else 0
            episode = Episode(anchor=fix, envelope=contract.envelope_pose, reacquired=episode.reacquired + gained)
        return episode

    def _graph_only(self, contract: SpatialContract, dt: float, radius: float) -> bool:
        """A graph pose near the origin, older than one committed dock leg: not a short dropout."""
        fix = contract.origin_fix
        return (fix is not None and fix.valid and fix.source == "graph"
                and fix.age > commit_dwell_ticks(self.docking.cruise, dt)
                and math.hypot(fix.x, fix.z) <= radius)

    def _reacquire(self, context: DecisionFrameContext, contract: SpatialContract, eps: float, episode: Episode, *,
                   commit: DockCommit | None, command: ProposedVehicleCommand | None, reason: str,
                   plan: Callable[[int], DockPlan] | None = None,
                   ) -> tuple[ProposedVehicleCommand | None, str, Episode, DockCommit | None]:
        """One clearance-checked return to the last ray pose, then one different terminal approach.

        On a dock, ``plan`` computes, without side effects, a leg in a given direction. The different
        approach is credited only when that leg actually drives that way this tick; its commit is then
        returned for staging. Otherwise the attempt is exhausted and no proposal is returned.
        """
        if episode.anchor is None or episode.stage == "spent":
            return command, reason, episode, None
        if episode.stage == "approach":
            return (*_approach_tick(episode, commit, command, reason), None)
        if episode.stage == "idle":
            episode = replace(episode, stage="returning", tried=0 if commit is None else commit.direction)
        anchor, fix = episode.anchor, contract.origin_fix
        assert fix is not None
        if (math.hypot(fix.x - anchor.x, fix.z - anchor.z) <= self.docking.position_tolerance
                and abs(math.remainder(fix.heading - anchor.heading, math.tau)) <= self.docking.heading_tolerance):
            return _arrive(context, episode, commit, command=command, reason=reason, plan=plan)
        back = drive_toward(contract, (anchor.x, anchor.z), self.docking, eps=eps, heading=anchor.heading,
                            moving=moving_direction(context.shared_memory))
        if back is None:
            return None, "reacquisition exhausted", replace(episode, stage="exhausted"), None
        return back, "return to last ray pose", episode, None

    def _publish(self, shared: SharedMemory, tick: int, episode: Episode) -> None:
        REACQUIRE.write(shared, Reacquisition(tick, PUBLISHED.get(episode.stage, "idle"), episode.reacquired))
        # Exhaustion is reported once; the episode then waits for a new ray.
        shared[REACQUIRE_KEY] = replace(episode, stage=AFTER_PUBLISH.get(episode.stage, episode.stage))

    def _home(
        self, context: DecisionFrameContext, contract: SpatialContract, eps: float, *, track: bool,
    ) -> tuple[ProposedVehicleCommand | None, tuple[float, float], str]:
        shared = _memory(context)
        held = shared.get(HOME_KEY)
        (goal, reason), hold = home_goal(contract, eps, held if isinstance(held, HomeHold) else HomeHold())
        heading = None
        fix = contract.origin_fix
        if (fix is not None and fix.valid and fix.source == "graph" and goal == (0.0, 0.0)
                and math.hypot(fix.x, fix.z) <= self.dock_radius):
            # Aim for the heading of the stored origin view to regain overlap.
            heading = 0.0
        command = drive_toward(contract, goal, self.driving, eps=eps, heading=heading, moving=moving_direction(shared))
        if track:
            if command is None:
                shared.pop(HOME_KEY, None)
            else:
                shared[HOME_KEY] = hold
        return command, goal, reason

    def _dock(self, context: DecisionFrameContext, contract: SpatialContract,
              goal: tuple[float, float], heading: float, *, commit: DockCommit, dt: float, travel_pose: OriginFix,
              measurement: OriginFix, live: tuple[tuple[float, float], float] | None = None,
              ) -> DockPlan:
        """Plan the committed leg without writing shared memory. The mission machine decides the stop.

        ``live`` is the goal on the current measurement. When the carried leg misses the box
        there, the leg planned on the measurement is driven and the carried reference is
        reseeded on that measurement.
        """
        shared = _memory(context)
        travel = _advanced_travel(commit, travel_pose)
        kinematics = contract.kinematics
        radius, lag = (0.0, None) if kinematics is None else (kinematics.turn_radius, kinematics.lag)
        dwell_complete = commit.direction != 0 and (
            context.frame_index - commit.tick >= commit_dwell_ticks(self.docking.cruise, dt)
            or travel >= radius / 2.0
        )
        reaction = 0.0 if lag is None else lag + max(dt, 0.0)
        driven = dock_drive(
            contract, goal, self.docking, eps=_eps(shared), heading=heading,
            committed=commit.direction, dwell_complete=dwell_complete, reaction=reaction,
            moving_hint=moving_direction(shared), box=self.stop_box,
            held=commit.leg, progress=travel - commit.leg_from, live=live,
            motion=prior_application(context).motion,
        )
        if driven.reseed and contract.envelope_pose is not None:
            envelope = contract.envelope_pose
            commit = replace(commit, ox=measurement.x - envelope.x, oz=measurement.z - envelope.z,
                             oh=measurement.heading - envelope.heading, leg=None, leg_from=travel)
        proposed = _next_commit(commit, driven.direction, travel, tick=context.frame_index, pose=travel_pose,
                                leg=driven.leg, reseeded=driven.reseed)
        return DockPlan(driven.command, proposed, driven.leg is not None)


def _approach_tick(episode: Episode, commit: DockCommit | None, command: ProposedVehicleCommand | None,
                   reason: str) -> tuple[ProposedVehicleCommand | None, str, Episode]:
    """The different approach in force: kept, or exhausted once released without a capture or a new ray."""
    if commit is None:  # the home leg after the approach is the existing path
        return command, reason, episode
    if not episode.approach and commit.direction:
        return command, reason, replace(episode, approach=commit.direction)
    if commit.direction in (0, episode.approach) or commit.leg is not None:
        # Still the approach, or a terminal leg was planned last tick: not a release without a capture.
        return command, reason, episode
    return None, "reacquisition exhausted", replace(episode, stage="exhausted")


def _arrive(context: DecisionFrameContext, episode: Episode, commit: DockCommit | None, *,
            command: ProposedVehicleCommand | None, reason: str, plan: Callable[[int], DockPlan] | None,
            ) -> tuple[ProposedVehicleCommand | None, str, Episode, DockCommit | None]:
    """Arrived at the last ray pose without a new ray: the next leg must differ from the one that lost it.

    On a dock the approach is credited only with a ``plan`` command that drives it this tick, and
    only that plan's commit is proposed for staging.
    """
    approach = -episode.tried
    if plan is not None and approach:  # a dock: ``plan`` is given with the dock commit
        proposal = plan(approach)
        applied = proposal.command
        if applied is None or applied.throttle * approach <= 0.0:
            return None, "reacquisition exhausted", replace(episode, stage="exhausted"), None
        return applied, "different approach", replace(episode, stage="approach", approach=approach), proposal.commit
    staged = None if commit is None else DockCommit(direction=approach, tick=context.frame_index)
    return command, reason, replace(episode, stage="approach", approach=approach), staged


def _drives(command: ProposedVehicleCommand | None, direction: int) -> bool:
    """Whether ``command`` moves in the nonzero ``direction``."""
    return command is not None and command.throttle * direction > 0.0


def _eps(shared: SharedMemory) -> float:
    """The mission's risk level; 0 before the mission publishes one."""
    mission = MISSION.read(shared)
    return 0.0 if mission is None else mission.eps


def _memory(context: DecisionFrameContext) -> SharedMemory:
    """The cycle's shared memory: ``propose`` returns before any planning without one."""
    shared = context.shared_memory
    assert shared is not None
    return shared


def _drop_stale_state(shared: SharedMemory, phase: str | None) -> None:
    """The dock leg lives in dock, the home hold in home, the reacquisition episode while latched."""
    for key, kept in ((DOCK_KEY, phase == "dock"), (PENDING_KEY, phase == "dock"), (HOME_KEY, phase == "home"),
                      (REACQUIRE_KEY, phase in LATCHED)):
        if not kept:
            shared.pop(key, None)


def _stage(context: DecisionFrameContext, commit: DockCommit, command: ProposedVehicleCommand | None, *,
           confirmed: Episode, selected: Episode) -> Episode:
    """Stage this decision's dock proposal: its identity, tick, direction, commit and any different approach.

    Returns the episode to publish now: the confirmed one while a newly selected approach is only staged.
    """
    approach = selected if selected.stage == "approach" and confirmed.stage != "approach" else None
    shared = _memory(context)
    held = shared.get(PENDING_KEY)
    consumed = held.consumed if isinstance(held, Pending) else None
    direction = 0 if command is None or command.throttle == 0.0 else (1 if command.throttle > 0.0 else -1)
    shared[PENDING_KEY] = Pending(proposal_id_for(Homing.plugin_id, context.frame_id), context.frame_index,
                                  direction, commit, approach, consumed)
    return selected if approach is None else confirmed


def _reconcile(context: DecisionFrameContext) -> str:
    """Consume the staged dock proposal once against the latest application (``ledger.credit``).

    Credited: its commit, and any different approach, become the confirmed state. Otherwise the last
    confirmed state stays in force. Measured motion is read from poses, never from credit.
    """
    shared = _memory(context)
    held = shared.get(PENDING_KEY)
    if not isinstance(held, Pending) or held.proposal_id is None:
        return NO_STAGE
    outcome = credit(prior_application(context), proposal_id=held.proposal_id, direction=held.direction,
                     consumed=held.consumed)
    consumed = held.consumed
    if outcome == CREDITED:
        consumed = held.proposal_id
        if held.commit is not None:
            shared[DOCK_KEY] = held.commit
        episode = shared.get(REACQUIRE_KEY)
        if held.episode is not None and isinstance(episode, Episode) and episode.anchor == held.episode.anchor:
            shared[REACQUIRE_KEY] = held.episode
    shared[PENDING_KEY] = Pending(consumed=consumed)
    return outcome


def _anchor_exhausted(shared: SharedMemory) -> bool:
    """The mission's graph-stop anchor can no longer certify any stop (``graph_guard.exhausted``)."""
    raw = shared.get(STATE_KEY)
    return isinstance(raw, PhaseState) and raw.guard is not None and exhausted(raw.guard)


def _commit(shared: SharedMemory) -> tuple[DockCommit, float]:
    """The leg recorded last tick, and the measured decision interval."""
    held = shared.get(DOCK_KEY)
    commit = held if isinstance(held, DockCommit) else DockCommit()
    raw = shared.get(STATE_KEY)
    state = raw if isinstance(raw, PhaseState) else None
    return commit, (0.0 if state is None else state.dt_s)


def _dock_reference(
    measurement: OriginFix, envelope: OriginFix | None, commit: DockCommit,
) -> tuple[OriginFix, DockCommit]:
    if envelope is None:
        return measurement, commit
    if commit.direction and commit.ox is not None and commit.oz is not None and commit.oh is not None:
        carried = replace(measurement, x=envelope.x + commit.ox, z=envelope.z + commit.oz,
                          heading=envelope.heading + commit.oh)
        # Two registrations within the ray gate can disagree by at most twice it.
        inconsistent = measurement.source == "ray_registration" and (
            math.hypot(measurement.x - carried.x, measurement.z - carried.z) > 2 * RAY_POSITION_GATE
            or abs(math.remainder(measurement.heading - carried.heading, math.tau)) > 2 * RAY_HEADING_GATE
        )
        if not inconsistent:
            return carried, commit
    return measurement, replace(commit, ox=measurement.x - envelope.x, oz=measurement.z - envelope.z,
                                oh=measurement.heading - envelope.heading)


def _advanced_travel(commit: DockCommit, pose: OriginFix) -> float:
    if not commit.direction or commit.x is None or commit.z is None:
        return commit.travel
    return commit.travel + math.hypot(pose.x - commit.x, pose.z - commit.z)


def _next_commit(commit: DockCommit, direction: int, travel: float, *, tick: int, pose: OriginFix,
                 leg: Capture | None = None, reseeded: bool = False) -> DockCommit:
    """The commit a dock plan proposes: a new leg on a direction change, else the leg in force advanced."""
    if direction != commit.direction:
        # A reseeded leg was planned on the measurement: its offset is carried whatever its direction.
        offset = dict(ox=commit.ox, oz=commit.oz, oh=commit.oh) if reseeded else {}
        return DockCommit(direction=direction, tick=tick, x=pose.x, z=pose.z, leg=leg, **offset)
    # A setup leg keeps its start while the same first leg is driven, so its length is measured.
    same = (leg is not None and commit.leg is not None and leg.kind == commit.leg.kind == "setup"
            and leg.end == commit.leg.end and leg.arc.curvature == commit.leg.arc.curvature)
    return replace(commit, travel=travel, x=pose.x, z=pose.z, leg=leg, leg_from=commit.leg_from if same else travel)


def home_goal(
    contract: SpatialContract, eps: float, hold: HomeHold,
) -> tuple[tuple[tuple[float, float], str], HomeHold]:
    """Take a direct line home when clear, following portals around known obstacles."""
    graph, fix = contract.graph, contract.origin_fix
    origin = next((place for place in graph.places if place.is_origin), None)
    if origin is None or fix is None or graph.current_place is None:
        return ((0.0, 0.0), "origin"), HomeHold()
    z_score = NormalDist().inv_cdf(1.0 - eps)
    target = body_point(fix, origin.x, origin.z)
    direct_clear = lower_bound(contract.envelope, math.atan2(target[1], target[0]), z_score) >= math.hypot(*target) - 0.03
    if not direct_clear or occluded(contract.envelope, target, z_score, slack=0.03):
        waypoint, hold = _home_waypoint(contract, origin.place_id, z_score, hold)
        if waypoint is not None:
            point = body_point(fix, *waypoint[0])
            if occluded(contract.envelope, point, z_score, slack=0.03):
                # A portal may have been traversed along a curve. Its end
                # point can be behind a jamb from a different arrival angle.
                gap = open_bearing(contract.envelope, point, z_score, depth=0.35, inset=1)
                if gap is not None:
                    bearing, travel = gap
                    heading = fix.heading + bearing
                    reach = min(travel - 0.12, max(0.35, math.hypot(*point)))
                    goal = (fix.x + reach * math.cos(heading), fix.z + reach * math.sin(heading))
                    return (goal, "portal opening"), HomeHold()
            return waypoint, hold
    return ((origin.x, origin.z), origin.place_id), HomeHold()


def _home_waypoint(
    contract: SpatialContract, origin_id: str, z_score: float, hold: HomeHold,
) -> tuple[tuple[tuple[float, float], str] | None, HomeHold]:
    graph, fix = contract.graph, contract.origin_fix
    assert fix is not None and graph.current_place is not None
    path = route(graph, graph.current_place, origin_id) or []
    places = {place.place_id: (place.x, place.z) for place in graph.places}
    raw = route_waypoint(contract, origin_id, z_score)
    held_id = hold.place_id
    if held_id not in path[1:] or held_id not in places:
        return raw, HomeHold(None if raw is None else raw[1])

    held_point = places[held_id]
    held_body = body_point(fix, *held_point)
    held_index = path.index(held_id)
    if math.hypot(*held_body) > WAYPOINT_REACHED:
        if (hold.advancing
                and lower_bound(contract.envelope, math.atan2(held_body[1], held_body[0]), z_score)
                >= MIN_TRAVEL + MARGIN
                and not occluded(contract.envelope, held_body, z_score, slack=0.03)):
            return (held_point, held_id), hold
        return raw, HomeHold(None if raw is None else raw[1])

    # Only a waypoint actually commanded and reached can establish progress.
    # A raw pick earlier on the same route would send the vehicle backwards.
    backwards = raw is not None and raw[1] in path and path.index(raw[1]) < held_index
    if hold.advancing or backwards:
        for place_id in path[held_index + 1:]:
            point = places[place_id]
            body = body_point(fix, *point)
            distance = math.hypot(*body)
            if distance <= WAYPOINT_REACHED:
                continue
            if (lower_bound(contract.envelope, math.atan2(body[1], body[0]), z_score) >= MIN_TRAVEL + MARGIN
                    and not occluded(contract.envelope, body, z_score, slack=0.03)):
                return (point, place_id), HomeHold(place_id, True)
            # An obstructed next portal must use the ordinary route/recovery path.
            break
    return raw, HomeHold(None if raw is None else raw[1])
