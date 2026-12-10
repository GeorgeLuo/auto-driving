from dataclasses import replace
import math
import unittest
from unittest.mock import patch

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.proposal.plugins.homing.plugin import HOME_KEY, HomeHold, Homing, _home_waypoint, home_goal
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

    def test_home_uses_default_selection_until_route_would_move_backwards(self):
        blocked = _home_route(blocked_bearings=(math.pi, -math.pi / 2))
        clear = _home_route()
        _, first = home_goal(blocked, 0.02, HomeHold())
        self.assertEqual(first.place_id, "first")
        _, next_hold = home_goal(clear, 0.02, first)
        self.assertEqual(next_hold.place_id, "second")
        self.assertFalse(next_hold.advancing)

    def test_home_advances_on_reached_command_only_and_releases_blocked_suffix(self):
        seam = _home_route(pose=fix(0, 0.51))
        raw = ((0, 0), "start")
        module = "implementations.decision_cycle.proposal.plugins.homing.plugin"
        with patch(module + ".route_waypoint", return_value=raw):
            chosen, hold = _home_waypoint(seam, "origin", 2.0, HomeHold("first"))
            self.assertEqual(chosen[1], "second")
            self.assertTrue(hold.advancing)
            chosen, held = _home_waypoint(seam, "origin", 2.0, hold)
            self.assertEqual(chosen[1], "second")
            self.assertEqual(held, hold)
            with patch(module + ".lower_bound", return_value=0.0):
                chosen, released = _home_waypoint(seam, "origin", 2.0, HomeHold("first"))
            self.assertEqual(chosen, raw)
            self.assertFalse(released.advancing)

    def test_home_advances_past_reached_waypoint_into_unseen_clearance(self):
        graph = PlaceGraph(
            places=(place("start", 0), place("earlier", 0.4), place("reached", 0, 0.2),
                    place("next", -0.5), place("origin", -1)),
            portals=(portal("start", "earlier"), portal("earlier", "reached"),
                     portal("reached", "next"), portal("next", "origin")),
            current_place="start",
        )
        view = envelope()
        hidden = tuple(abs(math.remainder(b - math.pi, math.tau)) < math.pi / 3 for b in view.bearings)
        view = replace(view, tau=tuple(0.16 if h else d for h, d in zip(hidden, view.tau, strict=True)),
                       provenance=tuple("abstain" if h else p for h, p in zip(hidden, view.provenance, strict=True)))
        seam = contract(graph=graph, envelope=view, origin_fix=fix(0, 0.2))
        raw, _ = home_goal(seam, 0.02, HomeHold())
        advanced, held = home_goal(seam, 0.02, HomeHold("reached"))
        self.assertEqual(raw[1], "earlier")
        self.assertEqual(advanced[1], "next")
        self.assertTrue(held.advancing)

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

    def test_home_does_not_record_an_uncommanded_waypoint(self):
        shared = {HOME_KEY: HomeHold("first")}
        active = mission("home", "homing", target=None)
        module = "implementations.decision_cycle.proposal.plugins.homing.plugin"
        with patch(module + ".drive_toward", return_value=None):
            candidate = Homing().propose(context(shared, 1, _home_route(), active=active))
        self.assertEqual(candidate.lifecycle, "inactive")
        self.assertNotIn(HOME_KEY, shared)

    def test_home_hold_is_cleared_on_phase_exit(self):
        shared = {HOME_KEY: HomeHold("first", True)}
        active = mission("stop", "homing", target=None)
        Homing().propose(context(shared, 1, contract(), active=active))
        self.assertNotIn(HOME_KEY, shared)
