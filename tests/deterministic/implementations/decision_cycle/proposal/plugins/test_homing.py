from dataclasses import replace
import math
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.plugins.homing.plugin import HOME_KEY, HomeHold, Homing, home_goal
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import (
    contract, context, envelope, fix, mission, place, portal,
)


def _home_route(*, blocked_bearings=(math.pi,), pose=None, current_place="start"):
    graph = PlaceGraph(
        places=(place("start", 0), place("first", 0, 0.6), place("second", 0, -0.7), place("origin", -1)),
        portals=(portal("start", "first"), portal("first", "second"), portal("second", "origin")),
        current_place=current_place,
    )
    view = envelope()
    depths = tuple(
        0.2 if any(abs(math.remainder(bearing - blocked, math.tau)) < math.pi / 5
                   for blocked in blocked_bearings) else depth
        for bearing, depth in zip(view.bearings, view.tau, strict=True)
    )
    return contract(graph=graph, envelope=replace(view, tau=depths), origin_fix=pose or fix())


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

    def test_home_keeps_a_clear_waypoint_when_a_farther_one_opens(self):
        shared = {}
        plugin = Homing()
        active = mission("home", "homing", target=None)
        blocked = _home_route(blocked_bearings=(math.pi, -math.pi / 2))
        plugin.propose(context(shared, 1, blocked, active=active))
        self.assertEqual(shared[HOME_KEY].place_id, "first")
        clear = _home_route()
        self.assertEqual(home_goal(clear, active.eps, HomeHold())[0][1], "second")
        plugin.propose(context(shared, 2, clear, active=active))
        self.assertEqual(shared[HOME_KEY].place_id, "first")

    def test_home_remembers_reached_waypoints_as_the_pose_moves_away(self):
        _, reached = home_goal(_home_route(pose=fix(0, 0.51)), 0.02, HomeHold("first"))
        self.assertEqual(reached.reached, frozenset({"first"}))
        blocked = _home_route(blocked_bearings=(math.pi, -math.pi / 2))
        _, next_hold = home_goal(blocked, 0.02, reached)
        self.assertEqual(next_hold.place_id, "second")
        self.assertEqual(home_goal(blocked, 0.02, HomeHold())[0][1], "first")

    def test_home_releases_a_waypoint_on_occlusion_off_route_or_direct_clearance(self):
        cases = (
            (_home_route(blocked_bearings=(math.pi, math.pi / 2)), "second"),
            (_home_route(current_place="first"), "second"),
            (_home_route(blocked_bearings=()), None),
        )
        for seam, new_id in cases:
            with self.subTest(new_id=new_id, current=seam.graph.current_place):
                _, held = home_goal(seam, 0.02, HomeHold("first"))
                self.assertEqual(held.place_id, new_id)

    def test_home_hold_is_cleared_on_phase_exit(self):
        shared = {HOME_KEY: HomeHold("first", frozenset({"second"}))}
        active = mission("stop", "homing", target=None)
        Homing().propose(context(shared, 1, contract(), active=active))
        self.assertNotIn(HOME_KEY, shared)
