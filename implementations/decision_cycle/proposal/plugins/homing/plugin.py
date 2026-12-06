"""Homing: routes back to place 0, docks on the origin fix, and stops.

Home follows the cheapest route over traversed portals, one place at a time,
keeping the place it heads for until it reaches it or no clear arc leads there.
Dock drives onto the origin arriving at its heading, since a car-like body
cannot turn in place to fix its heading afterwards. Stop holds zero
throttle; the mission confirms the stop.
"""

from __future__ import annotations

import math
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix, SpatialContract
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Driving,
    body_point,
    drive_toward,
    lower_bound,
    moving_direction,
    occluded,
    open_bearing,
    sweep_command,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.commitment import Subgoal, drive_committed
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import (
    DOCK_RADIUS, FIX_MAX_AGE, WAYPOINT_REACHED, dock_fix, route_waypoint,
)

SUBGOAL_KEY = "proposal.homing.subgoal"


class Homing:
    plugin_id = "homing"

    def __init__(
        self, *, dock_cruise: float = 0.4, fix_max_age: int = FIX_MAX_AGE, dock_radius: float = DOCK_RADIUS,
        **driving: float,
    ) -> None:
        self.fix_max_age = fix_max_age
        self.dock_radius = dock_radius
        self.driving = Driving(**driving)  # pyright: ignore[reportArgumentType]
        self.docking = Driving(  # pyright: ignore[reportArgumentType]
            **{"position_tolerance": 0.14, "min_throttle": 0.15, **driving,
               "cruise": dock_cruise, "reverse_cruise": dock_cruise},
        )

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        contract, mission = SEAM.read(context.shared_memory), MISSION.read(context.shared_memory)
        if contract is None or mission is None or mission.active_plugin != self.plugin_id:
            return inactive(self.plugin_id, context, "not in charge")
        if mission.phase == "stop":
            return drive(self.plugin_id, context, ProposedVehicleCommand(steering=0.0, throttle=0.0), "stop",
                         confidence=0.9)
        if mission.phase == "dock":
            if dock_fix(contract.origin_fix, self.fix_max_age) is None:
                return inactive(self.plugin_id, context, "waiting for origin registration")
            goal, reason = (0.0, 0.0), "origin"
            command = drive_toward(contract, goal, self.docking, eps=mission.eps, heading=0.0,
                                   moving=moving_direction(context.shared_memory))
        else:
            command, goal, reason = self._home(context, contract, mission.eps)
        if command is None and mission.serving is not None:
            command = sweep_command(contract, mission.serving, goal=goal, creep=mission.creep_speed)
            reason = "near-field sweep"
        if command is None:
            return inactive(self.plugin_id, context, f"no clear arc toward {reason}")
        return drive(self.plugin_id, context, command, f"{mission.phase}: {reason}", confidence=0.9)

    def _home(self, context: DecisionFrameContext, contract: SpatialContract, eps: float
              ) -> tuple[ProposedVehicleCommand | None, tuple[float, float], str]:
        """Drive toward the kept place on the way home, or the next one when it is reached or out of reach."""
        moving = moving_direction(context.shared_memory)
        tried: list[Subgoal] = []

        def toward(subgoal: Subgoal) -> ProposedVehicleCommand | None:
            tried.append(subgoal)
            heading = _origin_view_heading(contract.origin_fix, subgoal.point, self.dock_radius)
            return drive_toward(contract, subgoal.point, self.driving, eps=eps, heading=heading, moving=moving)

        def choose() -> tuple[tuple[float, float], None, str]:
            point, label = home_goal(contract, eps)
            return point, None, label

        command = drive_committed(context.shared_memory, SUBGOAL_KEY, "home", contract, choose=choose, drive=toward,
                                  tolerance=WAYPOINT_REACHED, heading_tolerance=self.driving.heading_tolerance)
        return command, tried[-1].point, tried[-1].label


def _origin_view_heading(fix: OriginFix | None, goal: tuple[float, float], dock_radius: float) -> float | None:
    """Near the origin on a graph fix, aim for the heading of the stored origin view to regain overlap."""
    if fix is None or not fix.valid or fix.source != "graph" or goal != (0.0, 0.0):
        return None
    return 0.0 if math.hypot(fix.x, fix.z) <= dock_radius else None


def home_goal(contract: SpatialContract, eps: float) -> tuple[tuple[float, float], str]:
    """Take a direct line home when clear, following portals around known obstacles."""
    graph, fix = contract.graph, contract.origin_fix
    origin = next((place for place in graph.places if place.is_origin), None)
    if origin is None or fix is None or graph.current_place is None:
        return (0.0, 0.0), "origin"
    z_score = NormalDist().inv_cdf(1.0 - eps)
    target = body_point(fix, origin.x, origin.z)
    direct_clear = lower_bound(contract.envelope, math.atan2(target[1], target[0]), z_score) >= math.hypot(*target) - 0.03
    if not direct_clear or occluded(contract.envelope, target, z_score, slack=0.03):
        waypoint = route_waypoint(contract, origin.place_id, z_score)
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
                    return (fix.x + reach * math.cos(heading), fix.z + reach * math.sin(heading)), "portal opening"
            return waypoint
    return (origin.x, origin.z), origin.place_id
