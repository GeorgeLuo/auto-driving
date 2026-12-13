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

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix, SpatialContract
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
# Phases the reacquisition episode survives: the return leg, dock, and the recovery that interrupts them.
LATCHED = ("home", "dock", "recover", "safe_hold")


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
        contract, mission = SEAM.read(shared), MISSION.read(shared)
        _drop_stale_state(shared, None if mission is None else mission.phase)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        if mission.phase == "stop":
            return drive(self.plugin_id, context, ProposedVehicleCommand(steering=0.0, throttle=0.0), "stop",
                         confidence=0.9)
        episode = self._note_ray(shared, contract)
        if mission.phase == "dock":
            if dock_drive_fix(contract.origin_fix, self.fix_max_age) is None:
                return inactive(self.plugin_id, context, "waiting for origin registration")
            command, goal, reason, driving_contract, episode = self._dock_phase(context, contract, mission, episode)
        else:
            driving_contract = contract
            command, goal, reason = self._home(context, contract, mission.eps, track=mission.phase == "home")
            _, dt = _commit(shared)
            if mission.phase == "home" and self._graph_only(contract, dt, self.dock_radius):
                command, reason, episode = self._reacquire(context, contract, mission.eps, episode,
                                                           commit=None, command=command, reason=reason)
        self._publish(shared, context.frame_index, episode)
        if command is None and mission.serving is not None:
            command = sweep_command(driving_contract, mission.serving, goal=goal, creep=mission.creep_speed)
            reason = "near-field sweep"
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {reason}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {reason}", confidence=0.9)

    def _dock_phase(self, context: DecisionFrameContext, contract: SpatialContract, mission, episode: Episode):
        """The committed dock leg on the origin fix, or the reacquisition attempt when it is graph-only."""
        measurement = dock_drive_fix(contract.origin_fix, self.fix_max_age)
        assert measurement is not None
        commit, dt = _commit(context.shared_memory)
        reference, commit = _dock_reference(measurement, contract.envelope_pose, commit)
        # The envelope lives in state.pose's body frame. Pre-rotate the origin into that
        # frame and hand dock_drive an identity fix so it does not rotate again.
        envelope_heading = None if contract.envelope_pose is None else contract.envelope_pose.heading
        goal = dock_body_goal(reference, envelope_heading)
        heading, reason = -reference.heading, "origin"
        driving_contract = replace(contract, origin_fix=OriginFix(
            0.0, 0.0, 0.0, measurement.covariance, measurement.source, measurement.age, measurement.valid,
        ))
        travel_pose = contract.envelope_pose or measurement
        live = (dock_body_goal(measurement, envelope_heading), -measurement.heading)
        command, leg_found = self._dock(context, driving_contract, goal, heading, commit=commit, dt=dt,
                                        travel_pose=travel_pose, measurement=measurement, live=live)

        def plan(direction: int) -> ProposedVehicleCommand | None:
            """The dock leg this tick with ``direction`` newly committed, stored as the leg in force."""
            fresh = replace(commit, direction=direction, tick=context.frame_index, travel=0.0, x=None, z=None,
                            leg=None, leg_from=0.0)
            return self._dock(context, driving_contract, goal, heading, commit=fresh, dt=dt,
                              travel_pose=travel_pose, measurement=measurement, live=live)[0]

        if self._graph_only(contract, dt, self.stop_box.limit) and (
                not leg_found or _anchor_exhausted(context.shared_memory)):
            command, reason, episode = self._graph_fallback(context, contract, mission.eps, episode,
                                                            commit=commit, command=command, reason=reason,
                                                            plan=plan)
        return command, goal, reason, driving_contract, episode

    def _graph_fallback(self, context: DecisionFrameContext, contract: SpatialContract, eps: float, episode: Episode,
                        *, commit: DockCommit, command: ProposedVehicleCommand | None, reason: str,
                        plan: Callable[[int], ProposedVehicleCommand | None] | None = None):
        """``_reacquire`` on a graph-only dock. A dock leg it displaces is not left committed."""
        shared = context.shared_memory
        stored = None if shared is None else shared.get(DOCK_KEY)
        chosen, reason, episode = self._reacquire(context, contract, eps, episode,
                                                  commit=commit, command=command, reason=reason, plan=plan)
        if chosen is not command and shared is not None and shared.get(DOCK_KEY) is stored:
            # The dock leg stored this tick is not the command applied: drop that commitment.
            shared[DOCK_KEY] = DockCommit(tick=context.frame_index)
        return chosen, reason, episode

    def _note_ray(self, shared, contract: SpatialContract) -> Episode:
        """Record an age-0 valid ray inside the dock entry radius. One reached mid-attempt is a reacquisition."""
        held = None if shared is None else shared.get(REACQUIRE_KEY)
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
                   plan: Callable[[int], ProposedVehicleCommand | None] | None = None,
                   ) -> tuple[ProposedVehicleCommand | None, str, Episode]:
        """One clearance-checked return to the last ray pose, then one different terminal approach.

        On a dock, ``plan`` drives a leg in a given direction. The different approach is credited
        only when the leg planned in it actually drives that way this tick; otherwise the attempt
        is exhausted and the leg it would have displaced is not left committed.
        """
        if episode.anchor is None or episode.stage == "spent":
            return command, reason, episode
        if episode.stage == "approach":
            return _approach_tick(episode, commit, command, reason)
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
            return None, "reacquisition exhausted", replace(episode, stage="exhausted")
        return back, "return to last ray pose", episode

    def _publish(self, shared, tick: int, episode: Episode) -> None:
        if shared is None:
            return
        status = episode.stage if episode.stage in ("returning", "approach", "exhausted") else "idle"
        REACQUIRE.write(shared, Reacquisition(tick, status, episode.reacquired))
        # Exhaustion is reported once; the episode then waits for a new ray.
        shared[REACQUIRE_KEY] = replace(episode, stage="spent") if episode.stage == "exhausted" else episode

    def _home(
        self, context: DecisionFrameContext, contract: SpatialContract, eps: float, *, track: bool,
    ) -> tuple[ProposedVehicleCommand | None, tuple[float, float], str]:
        shared = context.shared_memory
        held = None if shared is None else shared.get(HOME_KEY)
        (goal, reason), hold = home_goal(contract, eps, held if isinstance(held, HomeHold) else HomeHold())
        heading = None
        fix = contract.origin_fix
        if (fix is not None and fix.valid and fix.source == "graph" and goal == (0.0, 0.0)
                and math.hypot(fix.x, fix.z) <= self.dock_radius):
            # Aim for the heading of the stored origin view to regain overlap.
            heading = 0.0
        command = drive_toward(contract, goal, self.driving, eps=eps, heading=heading, moving=moving_direction(shared))
        if shared is not None and track:
            if command is None:
                shared.pop(HOME_KEY, None)
            else:
                shared[HOME_KEY] = hold
        return command, goal, reason

    def _dock(self, context: DecisionFrameContext, contract: SpatialContract,
              goal: tuple[float, float], heading: float, *, commit: DockCommit, dt: float, travel_pose: OriginFix,
              live: tuple[tuple[float, float], float] | None = None, measurement: OriginFix | None = None):
        """Drive the committed leg. The mission machine decides when the pose is a stop.

        ``live`` is the goal on the current measurement. When the carried leg misses the box
        there, the leg planned on the measurement is driven and the carried reference is
        reseeded on that measurement.
        """
        shared = context.shared_memory
        travel = _advanced_travel(commit, travel_pose)
        kinematics = contract.kinematics
        radius = 0.0 if kinematics is None else kinematics.turn_radius
        dwell_complete = commit.direction != 0 and (
            context.frame_index - commit.tick >= commit_dwell_ticks(self.docking.cruise, dt)
            or travel >= radius / 2.0
        )
        reaction = 0.0 if kinematics is None else kinematics.lag + (dt if dt > 0.0 else 0.0)
        mission = MISSION.read(shared)
        driven = dock_drive(
            contract, goal, self.docking, eps=0.0 if mission is None else mission.eps, heading=heading,
            committed=commit.direction, dwell_complete=dwell_complete, reaction=reaction,
            moving_hint=moving_direction(shared), box=self.stop_box,
            held=commit.leg, progress=travel - commit.leg_from, live=live,
        )
        if driven.reseed and measurement is not None and contract.envelope_pose is not None:
            envelope = contract.envelope_pose
            commit = replace(commit, ox=measurement.x - envelope.x, oz=measurement.z - envelope.z,
                             oh=measurement.heading - envelope.heading, leg=None, leg_from=travel)
        if shared is not None:
            _store_commit(shared, commit, driven.direction, travel, tick=context.frame_index, pose=travel_pose,
                          leg=driven.leg, reseeded=driven.reseed)
        return driven.command, driven.leg is not None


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
            command: ProposedVehicleCommand | None, reason: str,
            plan: Callable[[int], ProposedVehicleCommand | None] | None,
            ) -> tuple[ProposedVehicleCommand | None, str, Episode]:
    """Arrived at the last ray pose without a new ray: the next leg must differ from the one that lost it.

    On a dock the approach is credited only with a ``plan`` command that drives it this tick.
    """
    shared = context.shared_memory
    approach = -episode.tried
    if commit is not None and approach and plan is not None:
        applied = plan(approach)
        if applied is None or applied.throttle * approach <= 0.0:
            if shared is not None:
                shared[DOCK_KEY] = DockCommit(tick=context.frame_index)
            return None, "reacquisition exhausted", replace(episode, stage="exhausted")
        return applied, "different approach", replace(episode, stage="approach", approach=approach)
    if shared is not None and commit is not None:
        shared[DOCK_KEY] = DockCommit(direction=approach, tick=context.frame_index)
    return command, reason, replace(episode, stage="approach", approach=approach)

def _drop_stale_state(shared, phase: str | None) -> None:
    """The dock leg lives in dock, the home hold in home, the reacquisition episode while latched."""
    if shared is None:
        return
    for key, kept in ((DOCK_KEY, phase == "dock"), (HOME_KEY, phase == "home"), (REACQUIRE_KEY, phase in LATCHED)):
        if not kept:
            shared.pop(key, None)


def _anchor_exhausted(shared) -> bool:
    """The mission's graph-stop anchor can no longer certify any stop (``graph_guard.exhausted``)."""
    raw = None if shared is None else shared.get(STATE_KEY)
    return isinstance(raw, PhaseState) and raw.guard is not None and exhausted(raw.guard)


def _commit(shared) -> tuple[DockCommit, float]:
    """The leg recorded last tick, and the measured decision interval."""
    if shared is None:
        return DockCommit(), 0.0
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


def _store_commit(shared, commit: DockCommit, direction: int, travel: float, *, tick: int, pose: OriginFix,
                  leg: Capture | None = None, reseeded: bool = False) -> None:
    if direction != commit.direction:
        # A reseeded leg was planned on the measurement: its offset is carried whatever its direction.
        offset = dict(ox=commit.ox, oz=commit.oz, oh=commit.oh) if reseeded else {}
        shared[DOCK_KEY] = DockCommit(direction=direction, tick=tick, x=pose.x, z=pose.z, leg=leg, **offset)
        return
    # A setup leg keeps its start while the same first leg is driven, so its length is measured.
    same = (leg is not None and commit.leg is not None and leg.kind == commit.leg.kind == "setup"
            and leg.end == commit.leg.end and leg.arc.curvature == commit.leg.arc.curvature)
    shared[DOCK_KEY] = replace(commit, travel=travel, x=pose.x, z=pose.z, leg=leg,
                               leg_from=commit.leg_from if same else travel)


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
