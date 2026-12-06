"""Frontier explorer: brings the camera to bear on the frontier the mission targets.

It drives to the frontier's point and arrives facing the way the frontier
says to look. Unseen space on the way is no reason to detour, since driving
on reveals it. When a known obstacle hides the point it routes over the place
graph to the frontier's anchor place, one place at a time. From the anchor,
or when no route helps, it heads through the open stretch of the clearance
envelope nearest the point, lined up with it, as through a doorway. A goal,
once chosen, is kept until it is reached or no clear arc leads to it, so the
body does not rock between two goals whose thresholds its own motion crosses.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier, SpatialContract
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Driving,
    body_point,
    drive_toward,
    moving_direction,
    occluded,
    open_bearing,
    sweep_command,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.commitment import (
    Subgoal,
    drive_committed,
    kept_subgoal,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import Opening, opening_toward, route_waypoint

GAP_DEPTH = 0.35  # action-seconds of clearance a bearing needs to count as a way through
EDGE = 0.1  # action-seconds: an obstacle this close beyond a frontier's point does not hide it
GAP_MARGIN = 0.15  # action-seconds kept short of the far side of a way through
ALIGN_WITHIN = 0.4  # action-seconds from a viewpoint to start its final alignment
RETRY_ALIGN_WITHIN = 0.25  # close in farther before repeating an unsuccessful approach
APPROACH_KEY = "proposal.frontier_explorer.opening"
SUBGOAL_KEY = "proposal.frontier_explorer.subgoal"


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
        contract, mission = SEAM.read(context.shared_memory), MISSION.read(context.shared_memory)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        frontier = next((item for item in contract.graph.frontiers if item.frontier_id == mission.target), None)
        if mission.serving is not None and mission.serving.excitation == "rotational_sweep":
            kept = None if frontier is None else self._kept(context, contract, frontier)
            goal = (None if frontier is None else kept.point if kept is not None
                    else goal_for(contract, frontier, mission.eps)[0])
            command = sweep_command(contract, mission.serving, goal=goal, creep=mission.creep_speed)
            return drive(self.plugin_id, context, command, f"{mission.phase}: near-field sweep", confidence=0.8)
        if frontier is None:
            return inactive(self.plugin_id, context, "no frontier to explore")
        memory = context.shared_memory

        def toward(subgoal: Subgoal) -> tuple[ProposedVehicleCommand, str] | None:
            goal, heading, via = subgoal.point, subgoal.heading, subgoal.label
            if frontier.failed_attempts > 0 and memory is not None:
                held = memory.get(APPROACH_KEY)
                approach = held if isinstance(held, OpeningApproach) else None
                approach, staged = stage_opening(contract, frontier, approach, mission.eps)
                memory[APPROACH_KEY] = approach
                if staged is not None:
                    goal, heading, via = staged
            command = drive_toward(contract, goal, self.driving, eps=mission.eps, heading=heading,
                                   moving=moving_direction(memory))
            return None if command is None else (command, via)

        driven = drive_committed(memory, SUBGOAL_KEY, _objective(frontier), contract,
                                 choose=lambda: goal_for(contract, frontier, mission.eps), drive=toward,
                                 tolerance=self.driving.position_tolerance,
                                 heading_tolerance=self.driving.heading_tolerance)
        if driven is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {frontier.frontier_id}")
        command, via = driven
        return drive(self.plugin_id, context, command, f"{mission.phase}: {frontier.frontier_id} via {via}",
                     confidence=0.8)

    def _kept(self, context: DecisionFrameContext, contract: SpatialContract, frontier: Frontier) -> Subgoal | None:
        return kept_subgoal(context.shared_memory, SUBGOAL_KEY, _objective(frontier), contract,
                            tolerance=self.driving.position_tolerance,
                            heading_tolerance=self.driving.heading_tolerance)


def _objective(frontier: Frontier) -> tuple[str, float, float, float]:
    """A frontier and the view it publishes: a moved view is a new objective."""
    return frontier.frontier_id, frontier.x, frontier.z, frontier.facing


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


def goal_for(contract: SpatialContract, frontier: Frontier,
             eps: float) -> tuple[tuple[float, float], float | None, str]:
    """Where to drive next for ``frontier``, the heading to arrive at, and what the goal is.

    The frontier's point, facing its way, unless a known obstacle hides it.
    Then the next place on the route to the frontier's anchor, and from the
    anchor the way through nearest the point.
    """
    fix, graph = contract.origin_fix, contract.graph
    view = (frontier.x, frontier.z), frontier.facing, "view"
    if fix is None or graph.current_place is None:
        return view
    z_score = NormalDist().inv_cdf(1.0 - eps)
    ahead = body_point(fix, frontier.x, frontier.z)
    distance = math.hypot(*ahead)
    if not occluded(contract.envelope, ahead, z_score, slack=EDGE):
        aim = math.atan2(ahead[1], ahead[0]) + fix.heading
        align_within = RETRY_ALIGN_WITHIN if frontier.failed_attempts else ALIGN_WITHIN
        if distance > align_within and abs(math.remainder(frontier.facing - aim, math.tau)) > 0.75:
            return view[0], None, "approach"
        return view
    # A short clear ray can end on the near side of a wall. Look for a
    # bearing that carries the body past it before committing to a detour.
    gap = open_bearing(contract.envelope, ahead, z_score, depth=max(GAP_DEPTH, distance), inset=2)
    if gap is not None and abs(math.remainder(gap[0] - math.atan2(ahead[1], ahead[0]), math.tau)) < 0.7:
        return _gap_goal(fix.x, fix.z, fix.heading, gap, distance)
    waypoint = route_waypoint(contract, frontier.anchor, z_score)
    if waypoint is not None:
        return waypoint[0], None, waypoint[1]
    gap = open_bearing(contract.envelope, ahead, z_score, depth=min(GAP_DEPTH, distance), inset=1)
    if gap is None:
        return view
    return _gap_goal(fix.x, fix.z, fix.heading, gap, distance)


def _gap_goal(x: float, z: float, body_heading: float, gap: tuple[float, float],
              distance: float) -> tuple[tuple[float, float], float, str]:
    bearing, clearance = gap
    reach = max(0.0, min(clearance - GAP_MARGIN, max(distance, GAP_DEPTH)))
    heading = body_heading + bearing
    return (x + reach * math.cos(heading), z + reach * math.sin(heading)), heading, "gap"
