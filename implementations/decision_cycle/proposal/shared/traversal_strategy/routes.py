"""Routes over the place graph's portals, cheapest first.

An edge costs its length plus the spec's safety terms: uncertainty, low
passability, and a belief that it is blocked. Routes use only portals the
body has traversed or verified, so they lead back the way it came when
nothing better is known.
"""

from __future__ import annotations

import heapq
import math
from collections.abc import Iterator
from dataclasses import dataclass

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope, OriginFix, PlaceGraph, Portal, SpatialContract,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import MARGIN, body_point, lower_bound

WAYPOINT_REACHED = 0.15  # action-seconds
JAMB_DROP = 0.22  # clearance gained when the bearing moves from a jamb into the opening
DOCK_RADIUS = 0.6  # action-seconds from the origin where homing can start docking
FIX_MAX_AGE = 2  # decision ticks before docking requires a new origin registration
DOCK_RADIUS = 0.6  # action-seconds from place 0 where homing transitions to docking


def dock_fix(fix: OriginFix | None, max_age: int) -> OriginFix | None:
    """Docking needs a recent registration against the stored origin rays."""
    if fix is not None and fix.valid and fix.source == "ray_registration" and fix.age <= max_age:
        return fix
    return None


def dock_drive_fix(fix: OriginFix | None, max_age: int) -> OriginFix | None:
    """Pose homing may drive on while already in dock.

    A fresh ray registration wins. Otherwise a valid graph pose is driven,
    instead of idling until the fix ages out. A stale ray registration is
    neither: it is not fresh, and it is not the graph fallback.
    """
    fresh = dock_fix(fix, max_age)
    if fresh is not None:
        return fresh
    if fix is not None and fix.valid and fix.source == "graph":
        return fix
    return None


@dataclass(frozen=True)
class Opening:
    """A local estimate in the frame of place 0 from two returns on the near side of an opening."""

    x: float
    z: float
    heading: float  # normal pointing through the opening


def opening_toward(contract: SpatialContract, target: tuple[float, float], z_score: float) -> Opening | None:
    """Find a gap into the target's side of a wall, bounded by seen jambs."""
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return None
    envelope = contract.envelope
    tx, ty = body_point(fix, *target)
    options = []
    for first, last in _jamb_pairs(envelope, z_score):
        x, y = (first[0] + last[0]) / 2, (first[1] + last[1]) / 2
        if x * tx + y * ty <= 0:
            continue
        heading = math.atan2(first[0] - last[0], last[1] - first[1])
        if x * math.cos(heading) + y * math.sin(heading) < 0:
            heading += math.pi
        if not _beyond_opening(tx - x, ty - y, heading, kinematics.turn_radius):
            continue
        travel = math.hypot(x, y)
        angle = math.atan2(y, x)
        if lower_bound(envelope, angle, z_score) < travel + 0.10:
            continue
        opening = Opening(fix.x + travel * math.cos(angle + fix.heading),
                          fix.z + travel * math.sin(angle + fix.heading), heading + fix.heading)
        options.append((travel + math.hypot(tx - x, ty - y), opening))
    return min(options, key=lambda option: option[0])[1] if options else None


def _beyond_opening(dx: float, dy: float, heading: float, radius: float) -> bool:
    """Reserve staging for destinations deep on the far side and in the direction the opening leads."""
    cos, sin = math.cos(heading), math.sin(heading)
    depth = dx * cos + dy * sin
    lateral = dy * cos - dx * sin
    return depth >= max(2 * radius, abs(lateral))


def _jamb_pairs(envelope: ClearanceEnvelope, z_score: float
                ) -> Iterator[tuple[tuple[float, float], tuple[float, float]]]:
    """Each pair has short obstacle returns flanking a continuous stretch of longer clearance."""
    bearings = sorted(zip(envelope.bearings, envelope.tau, envelope.sigma, envelope.provenance, strict=True))
    if len(bearings) < 3:
        return
    bounds = [tau - z_score * sigma for _, tau, sigma, _ in bearings]
    count = len(bounds)
    for start, (bearing, _, _, source) in enumerate(bearings):
        if source == "abstain" or bounds[(start + 1) % count] < bounds[start] + JAMB_DROP:
            continue
        for width in range(3, min(12, count)):
            end = (start + width) % count
            if bearings[end][3] == "abstain" or bounds[(end - 1) % count] < bounds[end] + JAMB_DROP:
                continue
            interior = (bounds[(start + step) % count] for step in range(1, width))
            if min(interior) < max(bounds[start], bounds[end]) + JAMB_DROP / 2:
                continue
            other = bearings[end][0]
            first = bounds[start] * math.cos(bearing), bounds[start] * math.sin(bearing)
            last = bounds[end] * math.cos(other), bounds[end] * math.sin(other)
            if 0.10 <= math.dist(first, last) <= 0.85:
                yield first, last


def edge_cost(portal: Portal, length: float, *, beta_sigma: float, beta_p: float, beta_b: float) -> float:
    return (length + beta_sigma * portal.width_sigma
            + beta_p * -math.log(max(portal.passability, 1e-6))
            + beta_b * -math.log(max(1.0 - portal.blocked_belief, 1e-6)))


def route(graph: PlaceGraph, start: str, goal: str, *, beta_sigma: float = 1.0, beta_p: float = 1.0,
          beta_b: float = 2.0) -> list[str] | None:
    """Place ids from ``start`` to ``goal``, or None when no portals connect them."""
    places = {place.place_id: place for place in graph.places}
    if start not in places or goal not in places:
        return None
    neighbours: dict[str, list[tuple[str, float]]] = {place_id: [] for place_id in places}
    for portal in graph.portals:
        a, b = portal.places
        if a not in places or b not in places:
            continue
        cost = edge_cost(portal, math.hypot(places[a].x - places[b].x, places[a].z - places[b].z),
                         beta_sigma=beta_sigma, beta_p=beta_p, beta_b=beta_b)
        neighbours[a].append((b, cost))
        neighbours[b].append((a, cost))
    best = {start: 0.0}
    previous: dict[str, str] = {}
    queue = [(0.0, start)]
    while queue:
        cost, place = heapq.heappop(queue)
        if place == goal:
            path = [goal]
            while path[-1] != start:
                path.append(previous[path[-1]])
            return path[::-1]
        if cost > best[place]:
            continue
        for neighbour, step in neighbours[place]:
            total = cost + step
            if total < best.get(neighbour, math.inf):
                best[neighbour] = total
                previous[neighbour] = place
                heapq.heappush(queue, (total, neighbour))
    return None


def route_waypoint(
    contract: SpatialContract, goal: str, z_score: float, *, exclude: frozenset[str] = frozenset(),
) -> tuple[tuple[float, float], str] | None:
    """Skip intermediate portals only when there is verified clearance to do so."""
    graph, fix = contract.graph, contract.origin_fix
    if fix is None or graph.current_place is None:
        return None
    places = {place.place_id: place for place in graph.places}
    path = route(graph, graph.current_place, goal) or []
    # Places up to the furthest one the body already stands at are behind it. Offering them
    # again turns a reached waypoint back into the one before it, and the body shuttles between
    # two neighbours instead of continuing along the route.
    passed = max((index for index, place_id in enumerate(path) if index > 0
                  and math.hypot(*body_point(fix, places[place_id].x, places[place_id].z)) <= WAYPOINT_REACHED),
                 default=0)
    upcoming = []
    for place_id in path[passed + 1:]:
        if place_id in exclude:
            continue
        place = places[place_id]
        point = body_point(fix, place.x, place.z)
        distance = math.hypot(*point)
        if distance > WAYPOINT_REACHED:
            upcoming.append((place, point, distance))
    for place, point, distance in reversed(upcoming):
        if lower_bound(contract.envelope, math.atan2(point[1], point[0]), z_score) >= distance + MARGIN:
            return (place.x, place.z), place.place_id
    if upcoming:
        place = upcoming[0][0]
        return (place.x, place.z), place.place_id
    return None
