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
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier, SpatialContract
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Driving,
    body_point,
    drive_toward,
    moving_direction,
    occluded,
    open_bearing,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import route

WAYPOINT_REACHED = 0.2  # action-seconds
GAP_DEPTH = 0.5  # action-seconds of clearance a bearing needs to count as a way through
EDGE = 0.1  # action-seconds: an obstacle this close beyond a frontier's point does not hide it
GAP_MARGIN = 0.15  # action-seconds kept short of the far side of a way through


class FrontierExplorer:
    plugin_id = "frontier_explorer"

    def __init__(self, **driving: float) -> None:
        self.driving = Driving(**driving)  # pyright: ignore[reportArgumentType]

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        contract, mission = SEAM.read(context.shared_memory), MISSION.read(context.shared_memory)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        frontier = next((item for item in contract.graph.frontiers if item.frontier_id == mission.target), None)
        if frontier is None:
            return inactive(self.plugin_id, context, "no frontier to explore")
        goal, heading, via = goal_for(contract, frontier, mission.eps)
        command = drive_toward(contract, goal, self.driving, eps=mission.eps, heading=heading,
                               moving=moving_direction(context.shared_memory))
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {frontier.frontier_id}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {frontier.frontier_id} via {via}",
                     confidence=0.8)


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
        return view
    places = {place.place_id: place for place in graph.places}
    for place_id in (route(graph, graph.current_place, frontier.anchor) or [])[1:]:
        place = places[place_id]
        if math.hypot(place.x - fix.x, place.z - fix.z) > WAYPOINT_REACHED:
            return (place.x, place.z), None, place_id
    gap = open_bearing(contract.envelope, ahead, z_score, depth=min(GAP_DEPTH, distance))
    if gap is None:
        return view
    bearing, clearance = gap
    reach = max(0.0, min(clearance - GAP_MARGIN, max(distance, GAP_DEPTH)))
    heading = fix.heading + bearing
    return (fix.x + reach * math.cos(heading), fix.z + reach * math.sin(heading)), heading, "gap"
