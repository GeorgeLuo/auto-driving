from dataclasses import replace
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.plugins.homing.plugin import Homing
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, fix, mission, place, portal


class HomingTests(unittest.TestCase):
    def test_dock_is_inactive_without_a_valid_recent_ray_registration(self):
        plugin = Homing(fix_max_age=2)
        active = mission("dock", "homing", target=None)
        good = fix(0.3)
        for bad in (None, replace(good, age=3), replace(good, valid=False), replace(good, source="graph", valid=False)):
            with self.subTest(fix=bad):
                candidate = plugin.propose(context({}, 1, contract(origin_fix=bad), active=active))
                self.assertEqual(candidate.lifecycle, "inactive")
                self.assertIsNone(candidate.command)
        graph = replace(good, source="graph")
        driving = plugin.propose(context({}, 1, contract(origin_fix=graph), active=active))
        self.assertEqual(driving.lifecycle, "fresh")
        self.assertIsNotNone(driving.command)

    def test_dock_goes_to_origin_fix_in_reverse_and_slows_as_it_approaches(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        graph = PlaceGraph(places=(place("elsewhere", 1.0),), current_place="elsewhere")
        far = plugin.propose(context({}, 1, contract(graph=graph, origin_fix=fix(0.4)), active=active))
        near = plugin.propose(context({}, 2, contract(graph=graph, origin_fix=fix(0.16)), active=active))
        self.assertAlmostEqual(far.command.steering, 0)
        self.assertLess(far.command.throttle, near.command.throttle)
        self.assertLess(near.command.throttle, 0)
        stop = plugin.propose(context({}, 3, contract(), active=mission("stop", "homing", target=None)))
        self.assertEqual(stop.command.throttle, 0)

    def test_home_routes_via_portal_when_direct_bearing_is_abstain(self):
        from tests.deterministic.implementations.decision_cycle.spatial_fixtures import envelope
        plugin = Homing()
        active = mission("home", "homing", target=None)
        graph = PlaceGraph(
            places=(replace(place("place-0", 0.0, 0.0), is_origin=True), place("place-1", 0.0, 0.5),
                    place("place-2", 0.5, 0.5)),
            portals=(portal("place-0", "place-1"), portal("place-1", "place-2")),
            current_place="place-2",
        )
        # Direct line from (0.5, 0.5) to (0, 0) is 'abstain' and shorter than true distance, so it must route via place-1.
        env = replace(envelope(0.2), provenance=("abstain",) * len(envelope(0.2).bearings))
        candidate = plugin.propose(context({}, 1, contract(graph=graph, envelope=env, origin_fix=replace(fix(0.5, 0.5), source="graph")), active=active))
        self.assertIn("place-1", candidate.reason)
