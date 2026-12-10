from dataclasses import replace
from math import cos, pi
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import opening_toward, route, route_waypoint
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, envelope, place, portal


class RouteTests(unittest.TestCase):
    def test_route_avoids_short_portal_with_high_blocked_belief(self):
        graph = PlaceGraph(
            places=(place("origin", 0), place("bend", 0.5, 0.25), place("end", 1), place("isolated", 2)),
            portals=(portal("origin", "end", blocked=0.99), portal("origin", "bend"), portal("bend", "end")),
            current_place="origin",
        )
        self.assertEqual(route(graph, "origin", "end"), ["origin", "bend", "end"])
        self.assertIsNone(route(graph, "origin", "isolated"))
        self.assertEqual(route_waypoint(contract(graph=graph, envelope=envelope(0.8)), "end", 0),
                         ((0.5, 0.25), "bend"))
        self.assertEqual(route_waypoint(contract(graph=graph), "end", 0), ((1.0, 0.0), "end"))
        self.assertIsNone(route_waypoint(
            contract(graph=graph), "end", 0, exclude=frozenset({"bend", "end"}),
        ))
        self.assertEqual(route_waypoint(
            contract(graph=graph, envelope=envelope(0.8)), "end", 0, exclude=frozenset({"bend"}),
        ), ((1.0, 0.0), "end"))

    def test_opening_uses_two_jambs_and_points_through_the_wall(self):
        wall = envelope(0.55)
        depths = tuple(2.0 if abs(bearing) < pi / 12 else 0.55 for bearing in wall.bearings)
        jambs = replace(wall, tau=depths)
        seam = contract(envelope=jambs)
        opening = opening_toward(seam, (2, 0), 0)
        self.assertIsNotNone(opening)
        self.assertAlmostEqual(opening.x, 0.55 * cos(pi / 12))
        self.assertAlmostEqual(opening.z, 0)
        self.assertAlmostEqual(opening.heading, 0)
        self.assertIsNone(opening_toward(seam, (0.8, 0), 0))
        unknown = replace(jambs, provenance=("abstain",) * len(jambs.bearings))
        self.assertIsNone(opening_toward(replace(seam, envelope=unknown), (2, 0), 0))
