"""Frontier explorer: brings the camera to bear on the frontier the mission targets.

It drives to the frontier's point and arrives facing the way the frontier
says to look. Unseen space on the way is no reason to detour, since driving
on reveals it. When a known obstacle hides the point it routes over the place
graph to the frontier's anchor place, one place at a time. From the anchor,
or when no route helps, it heads through the open stretch of the clearance
envelope nearest the point, lined up with it, as through a doorway.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier, SpatialContract
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import PhaseState
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Driving,
    ZERO_PARALLAX_CAP,
    body_point,
    commit_dwell_ticks,
    explore_drive,
    lower_bound,
    moving_direction,
    occluded,
    open_bearing,
    sweep_command,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import (
    WAYPOINT_REACHED, Opening, opening_toward, route, route_waypoint,
)

GAP_DEPTH = 0.35  # action-seconds of clearance a bearing needs to count as a way through
EDGE = 0.1  # action-seconds: an obstacle this close beyond a frontier's point does not hide it
GAP_MARGIN = 0.15  # action-seconds kept short of the far side of a way through
ALIGN_WITHIN = 0.4  # action-seconds from a viewpoint to start its final alignment
RETRY_ALIGN_WITHIN = 0.25  # close in farther before repeating an unsuccessful approach
APPROACH_KEY = "proposal.frontier_explorer.opening"
SUBGOAL_KEY = "proposal.frontier_explorer.subgoal"
COMMIT_KEY = "proposal.frontier_explorer.commit"
PROGRESS_KEY = "proposal.frontier_explorer.route_progress"

Goal = tuple[tuple[float, float], float | None, str]


@dataclass(frozen=True)
class SubgoalState:
    frontier_id: str
    kind: str
    place_id: str | None = None
    point: tuple[float, float] | None = None
    heading: float | None = None


@dataclass(frozen=True)
class RouteProgress:
    """The route step one approach to one frontier is driving: the held place it reached and the next one.

    It describes the step only while the current route still takes it. A reroute, a new
    approach or another plugin taking charge ends it.
    """

    frontier_id: str
    failed_attempts: int  # the approach this belongs to: memory counts each failed one
    step: tuple[str, str] | None = None  # (reached place, the place after it on the route when reached)


@dataclass(frozen=True)
class ExploreCommit:
    target: str
    direction: int = 0
    tick: int = 0
    travel: float = 0.0
    point: tuple[float, float] | None = None


@dataclass(frozen=True)
class OpeningApproach:
    """Commit to aligning with the same opening while the view of its jambs changes."""

    frontier_id: str
    opening: Opening
    until: int
    crossing: bool = False


class FrontierExplorer:
    plugin_id = "frontier_explorer"

    def __init__(self, **driving: float) -> None:
        self.driving = Driving(**driving)  # pyright: ignore[reportArgumentType]

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        shared = context.shared_memory
        if shared is None:
            return inactive(self.plugin_id, context, "not in charge")
        contract, mission = SEAM.read(shared), MISSION.read(shared)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            shared.pop(SUBGOAL_KEY, None)
            shared.pop(COMMIT_KEY, None)
            shared.pop(PROGRESS_KEY, None)
            return inactive(self.plugin_id, context, "not in charge")
        frontier = next((item for item in contract.graph.frontiers if item.frontier_id == mission.target), None)
        if frontier is None:
            shared.pop(SUBGOAL_KEY, None)
            shared.pop(COMMIT_KEY, None)
        if mission.serving is not None and mission.serving.excitation == "rotational_sweep":
            shared.pop(COMMIT_KEY, None)
            _subgoal_for(shared, mission.target)
            goal = None if frontier is None else goal_for(contract, frontier, mission.eps)[0]
            command = sweep_command(contract, mission.serving, goal=goal, creep=mission.creep_speed)
            return drive(self.plugin_id, context, command, f"{mission.phase}: near-field sweep", confidence=0.8)
        if frontier is None:
            return inactive(self.plugin_id, context, "no frontier to explore")
        (goal, heading, via), subgoal = _exploration_goal(shared, contract, frontier, mission.eps)
        command = self._drive(context, contract, frontier.frontier_id, goal, heading, eps=mission.eps)
        if command is None or subgoal is None:
            shared.pop(SUBGOAL_KEY, None)
        else:
            shared[SUBGOAL_KEY] = subgoal
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {frontier.frontier_id}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {frontier.frontier_id} via {via}",
                     confidence=0.8)

    def _drive(self, context: DecisionFrameContext, contract: SpatialContract, target: str,
               goal: tuple[float, float], heading: float | None, *, eps: float) -> ProposedVehicleCommand | None:
        shared, fix, kinematics = context.shared_memory, contract.origin_fix, contract.kinematics
        if fix is None or kinematics is None:
            if shared is not None:
                shared.pop(COMMIT_KEY, None)
            return None
        held = None if shared is None else shared.get(COMMIT_KEY)
        commit = held if isinstance(held, ExploreCommit) and held.target == target else ExploreCommit(target)
        phase = None if shared is None else shared.get(STATE_KEY)
        dt = phase.dt_s if isinstance(phase, PhaseState) else 0.0
        point = fix.x, fix.z
        travel = commit.travel + (0.0 if commit.point is None else math.dist(commit.point, point))
        cruise = min(self.driving.cruise, self.driving.reverse_cruise, ZERO_PARALLAX_CAP)
        tick = context.frame_index
        dwell_complete = commit.direction != 0 and (
            tick - commit.tick >= commit_dwell_ticks(cruise, dt) or travel >= kinematics.turn_radius / 2
        )
        command, direction = explore_drive(
            contract, goal, self.driving, eps=eps, heading=heading, committed=commit.direction,
            dwell_complete=dwell_complete, moving_hint=moving_direction(shared),
        )
        if shared is not None:
            if direction == 0:
                shared.pop(COMMIT_KEY, None)
            elif direction == commit.direction:
                shared[COMMIT_KEY] = replace(commit, travel=travel, point=point)
            else:
                shared[COMMIT_KEY] = ExploreCommit(target, direction, tick, point=point)
        return command


def _subgoal_for(shared: SharedMemory, target: str | None) -> SubgoalState | None:
    held = shared.get(SUBGOAL_KEY)
    if isinstance(held, SubgoalState):
        if held.frontier_id == target:
            return held
        shared.pop(SUBGOAL_KEY)
    return None


def _exploration_goal(shared: SharedMemory, contract: SpatialContract, frontier: Frontier,
                      eps: float) -> tuple[Goal, SubgoalState | None]:
    held = _subgoal_for(shared, frontier.frontier_id)
    progress = _route_progress(shared, contract, frontier, held)
    if frontier.failed_attempts > 0:
        opening = shared.get(APPROACH_KEY)
        approach = opening if isinstance(opening, OpeningApproach) else None
        approach, staged = stage_opening(contract, frontier, approach, eps)
        shared[APPROACH_KEY] = approach
        if staged is not None:
            return staged, None
    return _goal_with_hysteresis(contract, frontier, eps, held, behind=_behind(contract, frontier, progress))


def _route_progress(shared: SharedMemory, contract: SpatialContract, frontier: Frontier,
                    held: SubgoalState | None) -> RouteProgress:
    """Record a held route place once the body reaches it. A new frontier or a new approach starts afresh."""
    kept = shared.get(PROGRESS_KEY)
    progress = kept if isinstance(kept, RouteProgress) else None
    approach = RouteProgress(frontier.frontier_id, frontier.failed_attempts)
    if progress is None or (progress.frontier_id, progress.failed_attempts) != (approach.frontier_id,
                                                                                approach.failed_attempts):
        progress = approach
    path = _route_to(contract, frontier)
    if progress.step is not None and not _takes_step(path, progress.step):
        progress = replace(progress, step=None)
    reached = _reached_place(contract, held)
    if reached is not None and reached in path[:-1]:
        progress = replace(progress, step=(reached, path[path.index(reached) + 1]))
    shared[PROGRESS_KEY] = progress
    return progress


def _route_to(contract: SpatialContract, frontier: Frontier) -> list[str]:
    graph = contract.graph
    if graph.current_place is None:
        return []
    return route(graph, graph.current_place, frontier.anchor) or []


def _takes_step(path: list[str], step: tuple[str, str]) -> bool:
    """Whether the route still goes from the reached place straight to the same next place."""
    reached, following = step
    if reached not in path[:-1]:
        return False
    return path[path.index(reached) + 1] == following


def _reached_place(contract: SpatialContract, held: SubgoalState | None) -> str | None:
    """The held route place, if the body now stands within the reach radius of it."""
    fix = contract.origin_fix
    if fix is None or held is None or held.kind != "place":
        return None
    place = next((node for node in contract.graph.places if node.place_id == held.place_id), None)
    if place is None or math.hypot(*body_point(fix, place.x, place.z)) > WAYPOINT_REACHED:
        return None
    return place.place_id


def _behind(contract: SpatialContract, frontier: Frontier, progress: RouteProgress) -> frozenset[str]:
    """Route places up to the reached place of the step being driven, while the route still takes it.

    Offering one of them again sends the body back along the step it has just driven, and two
    neighbouring places can then take turns as the waypoint without progress.
    """
    path = _route_to(contract, frontier)
    if progress.step is None or not _takes_step(path, progress.step):
        return frozenset()
    return frozenset(path[:path.index(progress.step[0]) + 1])


def stage_opening(contract: SpatialContract, frontier: Frontier, approach: OpeningApproach | None, eps: float
                  ) -> tuple[OpeningApproach | None, tuple[tuple[float, float], float, str] | None]:
    """On a retry, aim a full turn radius before the jambs and cross on their normal."""
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return None, None
    z_score = NormalDist().inv_cdf(1.0 - eps)
    if approach is None or approach.frontier_id != frontier.frontier_id:
        target = frontier.x, frontier.z
        if not occluded(contract.envelope, body_point(fix, *target), z_score, slack=EDGE):
            return None, None
        opening = opening_toward(contract, target, z_score)
        if opening is None:
            return None, None
        approach = OpeningApproach(frontier.frontier_id, opening, contract.frame_index + 45)
    if contract.frame_index >= approach.until:
        return approach, None
    opening = approach.opening
    nx, nz = math.cos(opening.heading), math.sin(opening.heading)
    progress = (fix.x - opening.x) * nx + (fix.z - opening.z) * nz
    if progress >= 0.16:
        return replace(approach, until=contract.frame_index), None
    stage = opening.x - nx * kinematics.turn_radius, opening.z - nz * kinematics.turn_radius
    aligned = (math.hypot(fix.x - stage[0], fix.z - stage[1]) <= 0.12
               and abs(math.remainder(fix.heading - opening.heading, math.tau)) <= 0.30)
    if approach.crossing or aligned:
        through = opening.x + nx * 0.22, opening.z + nz * 0.22
        return replace(approach, crossing=True), (through, opening.heading, "aligned opening")
    if occluded(contract.envelope, body_point(fix, *stage), z_score, slack=EDGE):
        return approach, None
    return approach, (stage, opening.heading, "opening staging pose")


def goal_for(contract: SpatialContract, frontier: Frontier, eps: float) -> Goal:
    """Where to drive next for ``frontier``, the heading to arrive at, and what the goal is.

    The frontier's point, facing its way, unless a known obstacle hides it.
    Then the next place on the route to the frontier's anchor, and from the
    anchor the way through nearest the point.
    """
    return _goal_with_hysteresis(contract, frontier, eps, None)[0]


def _goal_with_hysteresis(contract: SpatialContract, frontier: Frontier, eps: float,
                          held: SubgoalState | None, *, behind: frozenset[str] = frozenset()) -> tuple[Goal, SubgoalState | None]:
    fix, graph = contract.origin_fix, contract.graph
    frontier_id = frontier.frontier_id
    view = (frontier.x, frontier.z), frontier.facing, "view"
    if fix is None or graph.current_place is None:
        return view, None
    z_score = NormalDist().inv_cdf(1.0 - eps)
    ahead = body_point(fix, frontier.x, frontier.z)
    distance = math.hypot(*ahead)
    bearing = math.atan2(ahead[1], ahead[0])
    hidden = occluded(contract.envelope, ahead, z_score, slack=EDGE)
    if held is not None and held.kind in ("place", "gap") and (
        hidden or lower_bound(contract.envelope, bearing, z_score) < distance - EDGE
    ):
        waypoint = _held_waypoint(contract, frontier, held, z_score)
        if waypoint is not None:
            return waypoint, held
    if hidden:
        return _occluded_goal(contract, frontier, ahead, z_score, behind=behind)
    aim = bearing + fix.heading
    align_within = RETRY_ALIGN_WITHIN if frontier.failed_attempts else ALIGN_WITHIN
    if held is not None and held.kind == "view" and contract.kinematics is not None:
        align_within += contract.kinematics.turn_radius
    if distance > align_within and abs(math.remainder(frontier.facing - aim, math.tau)) > 0.75:
        return (view[0], None, "approach"), None
    return view, SubgoalState(frontier_id, "view")


def _occluded_goal(contract: SpatialContract, frontier: Frontier, ahead: tuple[float, float],
                   z_score: float, *, behind: frozenset[str] = frozenset()) -> tuple[Goal, SubgoalState]:
    distance, bearing = math.hypot(*ahead), math.atan2(ahead[1], ahead[0])
    frontier_id = frontier.frontier_id
    # A short clear ray can end on the near side of a wall. Look for a
    # bearing that carries the body past it before committing to a detour.
    gap = open_bearing(contract.envelope, ahead, z_score, depth=max(GAP_DEPTH, distance), inset=2)
    if gap is None or abs(math.remainder(gap[0] - bearing, math.tau)) >= 0.7:
        waypoint = route_waypoint(contract, frontier.anchor, z_score, exclude=behind)
        if waypoint is not None:
            return (waypoint[0], None, waypoint[1]), SubgoalState(frontier_id, "place", place_id=waypoint[1])
        gap = open_bearing(contract.envelope, ahead, z_score, depth=min(GAP_DEPTH, distance), inset=1)
    if gap is None:
        return ((frontier.x, frontier.z), frontier.facing, "view"), SubgoalState(frontier_id, "view")
    fix = contract.origin_fix
    assert fix is not None
    point, heading, via = _gap_goal(fix.x, fix.z, fix.heading, gap, distance)
    return (point, heading, via), SubgoalState(frontier_id, "gap", point=point, heading=heading)


def _held_waypoint(contract: SpatialContract, frontier: Frontier, held: SubgoalState, z_score: float) -> Goal | None:
    fix, graph = contract.origin_fix, contract.graph
    if fix is None or graph.current_place is None:
        return None
    point, heading, via = held.point, held.heading, "gap"
    if held.kind == "place":
        path = route(graph, graph.current_place, frontier.anchor) or []
        if held.place_id not in path[1:]:
            return None
        place = next((node for node in graph.places if node.place_id == held.place_id), None)
        if place is None:
            return None
        point, heading, via = (place.x, place.z), None, place.place_id
    if point is None:
        return None
    body = body_point(fix, *point)
    if math.hypot(*body) <= WAYPOINT_REACHED or occluded(contract.envelope, body, z_score, slack=EDGE):
        return None
    return point, heading, via


def _gap_goal(x: float, z: float, body_heading: float, gap: tuple[float, float],
              distance: float) -> tuple[tuple[float, float], float, str]:
    bearing, clearance = gap
    reach = max(0.0, min(clearance - GAP_MARGIN, max(distance, GAP_DEPTH)))
    heading = body_heading + bearing
    return (x + reach * math.cos(heading), z + reach * math.sin(heading)), heading, "gap"
