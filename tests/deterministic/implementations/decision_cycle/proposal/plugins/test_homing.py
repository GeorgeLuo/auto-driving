from dataclasses import replace
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.plugins.homing.plugin import Homing
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, fix, mission, place


class HomingTests(unittest.TestCase):
    def test_dock_is_inactive_without_a_valid_recent_ray_registration(self):
        plugin = Homing(fix_max_age=2)
        active = mission("dock", "homing", target=None)
        good = fix(0.3)
        for bad in (None, replace(good, age=3), replace(good, valid=False), replace(good, source="graph")):
            with self.subTest(fix=bad):
                candidate = plugin.propose(context({}, 1, contract(origin_fix=bad), active=active))
                self.assertEqual(candidate.lifecycle, "inactive")
                self.assertIsNone(candidate.command)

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
