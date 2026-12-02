"""Routes over the place graph's portals, cheapest first.

An edge costs its length plus the spec's safety terms: uncertainty, low
passability, and a belief that it is blocked. Routes use only portals the
body has traversed or verified, so they lead back the way it came when
nothing better is known.
"""

from __future__ import annotations

import heapq
import math

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph, Portal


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
