"""Homing: routes back to place 0, docks on the origin fix, and stops.

Home follows the cheapest route over traversed portals, one place at a time.
Dock aims for a point behind the origin along its heading, then drives onto
the origin from there, so the body arrives facing the way it started; a
car-like body cannot turn in place to fix its heading afterwards. Stop holds
zero throttle; the mission confirms the stop.
"""

from __future__ import annotations

import math

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import SpatialContract
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import Driving, drive_toward
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import route

WAYPOINT_REACHED = 0.2  # action-seconds
APPROACH_TURNS = 2.0  # turn radii behind the origin where the final approach starts
ON_LINE = 0.12  # action-seconds off the origin's heading line still counted as on it
ALIGNED = 0.6  # radians


class Homing:
    plugin_id = "homing"

    def __init__(self, *, dock_cruise: float = 0.3, **driving: float) -> None:
        self.driving = Driving(**driving)  # pyright: ignore[reportArgumentType]
        self.docking = Driving(**{**driving, "cruise": dock_cruise})  # pyright: ignore[reportArgumentType]

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        contract, mission = SEAM.read(context.shared_memory), MISSION.read(context.shared_memory)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        if mission.phase == "stop":
            return drive(self.plugin_id, context, ProposedVehicleCommand(steering=0.0, throttle=0.0), "stop",
                         confidence=0.9)
        goal, reason = (dock_goal(contract) if mission.phase == "dock" else home_goal(contract))
        command = drive_toward(contract, goal, self.docking if mission.phase == "dock" else self.driving,
                               eps=mission.eps)
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {reason}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {reason}", confidence=0.9)


def home_goal(contract: SpatialContract) -> tuple[tuple[float, float], str]:
    """The next place on the route to place 0, or place 0 itself."""
    graph, fix = contract.graph, contract.origin_fix
    origin = next((place for place in graph.places if place.is_origin), None)
    if origin is None or fix is None or graph.current_place is None:
        return (0.0, 0.0), "origin"
    places = {place.place_id: place for place in graph.places}
    for place_id in (route(graph, graph.current_place, origin.place_id) or [])[1:]:
        place = places[place_id]
        if math.hypot(place.x - fix.x, place.z - fix.z) > WAYPOINT_REACHED:
            return (place.x, place.z), place_id
    return (origin.x, origin.z), origin.place_id


def dock_goal(contract: SpatialContract) -> tuple[tuple[float, float], str]:
    """The origin once behind it, on its heading line and facing it, else the approach point."""
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return (0.0, 0.0), "origin"
    approach = -APPROACH_TURNS * kinematics.turn_radius
    on_line = fix.x < 0.05 and abs(fix.z) <= ON_LINE and abs(fix.heading) <= ALIGNED
    near_approach = math.hypot(fix.x - approach, fix.z) <= WAYPOINT_REACHED
    if on_line or (near_approach and abs(fix.heading) <= ALIGNED):
        return (0.0, 0.0), "origin"
    return (approach, 0.0), "approach"
