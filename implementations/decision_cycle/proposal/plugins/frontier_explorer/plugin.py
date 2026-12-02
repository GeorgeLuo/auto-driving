"""Frontier explorer: drives toward the frontier the mission targets.

When the frontier's point is in clear view it heads straight for it.
Otherwise it routes over the place graph to the frontier's anchor place, one
place at a time, and approaches from there.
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
    lower_bound,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import route

WAYPOINT_REACHED = 0.2  # action-seconds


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
        goal, via = goal_for(contract, frontier, mission.eps)
        command = drive_toward(contract, goal, self.driving, eps=mission.eps)
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {frontier.frontier_id}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {frontier.frontier_id} via {via}",
                     confidence=0.8)


def goal_for(contract: SpatialContract, frontier: Frontier, eps: float) -> tuple[tuple[float, float], str]:
    """The frontier's point when the way is clear, else the next place on the route to its anchor."""
    fix, graph = contract.origin_fix, contract.graph
    if fix is None or graph.current_place is None:
        return (frontier.x, frontier.z), "direct"
    ahead = body_point(fix, frontier.x, frontier.z)
    clearance = lower_bound(contract.envelope, math.atan2(ahead[1], ahead[0]), NormalDist().inv_cdf(1.0 - eps))
    if math.hypot(*ahead) <= clearance or graph.current_place == frontier.anchor:
        return (frontier.x, frontier.z), "direct"
    path = route(graph, graph.current_place, frontier.anchor) or []
    places = {place.place_id: place for place in graph.places}
    for place_id in path[1:]:
        place = places[place_id]
        if math.hypot(place.x - fix.x, place.z - fix.z) > WAYPOINT_REACHED:
            return (place.x, place.z), place_id
    return (frontier.x, frontier.z), "direct"
