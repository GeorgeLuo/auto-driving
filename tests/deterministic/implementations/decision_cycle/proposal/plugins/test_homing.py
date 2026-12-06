from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.plugins.homing.plugin import Homing
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, fix, mission, place, portal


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

    def test_home_keeps_its_place_while_a_clear_arc_leads_there(self):
        from tests.deterministic.implementations.decision_cycle.spatial_fixtures import envelope
        plugin, shared = Homing(), {}
        active = mission("home", "homing", target=None)
        graph = PlaceGraph(
            places=(replace(place("place-0", 0.0, 0.0), is_origin=True), place("place-1", 0.0, 0.5),
                    place("place-2", 0.5, 0.5)),
            portals=(portal("place-0", "place-1"), portal("place-1", "place-2")),
            current_place="place-2",
        )
        start = replace(fix(0.5, 0.5, heading=-3 * pi / 4), source="graph")
        direct = plugin.propose(context(shared, 1, contract(graph=graph, origin_fix=start), active=active))
        self.assertIn("place-0", direct.reason)
        # The direct bearing turns unverified: chosen afresh, home would route via place-1.
        unverified = replace(envelope(0.2), provenance=("abstain",) * len(envelope(0.2).bearings))
        later = contract(frame_index=2, graph=graph, envelope=unverified, origin_fix=start)
        self.assertIn("place-1", plugin.propose(context({}, 2, later, active=active)).reason)
        self.assertIn("place-0", plugin.propose(context(shared, 2, later, active=active)).reason)
