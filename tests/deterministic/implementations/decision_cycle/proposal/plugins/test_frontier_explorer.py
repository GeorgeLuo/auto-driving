from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.proposal.plugins.frontier_explorer.plugin import (
    COMMIT_KEY, SUBGOAL_KEY, ExploreCommit, FrontierExplorer, SubgoalState, _goal_with_hysteresis, _held_waypoint,
    goal_for,
)
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import (
    context, contract, envelope, fix, frontier, mission, place, portal,
)


class FrontierExplorerTests(unittest.TestCase):
    def test_retry_gets_closer_before_turning_to_face_the_view(self):
        seam = contract()
        edge = replace(frontier(x=0.32), facing=pi / 2)
        retry = replace(edge, failed_attempts=1)
        self.assertEqual(goal_for(seam, edge, 0.02), ((0.32, 0.0), pi / 2, "view"))
        self.assertEqual(goal_for(seam, retry, 0.02), ((0.32, 0.0), None, "approach"))
        closer = replace(seam, origin_fix=fix(0.12))
        self.assertEqual(goal_for(closer, retry, 0.02), ((0.32, 0.0), pi / 2, "view"))

    def test_view_holds_through_a_turn_radius_beyond_the_approach_boundary(self):
        seam = contract()
        edge = replace(frontier(x=0.32), facing=pi / 2, failed_attempts=1)
        closer = replace(seam, origin_fix=fix(0.12))
        _, held = _goal_with_hysteresis(closer, edge, 0.02, None)
        self.assertEqual(held, SubgoalState("edge", "view"))
        goal, _ = _goal_with_hysteresis(seam, edge, 0.02, held)
        self.assertEqual(goal[1:], (pi / 2, "view"))
        farther = replace(seam, origin_fix=fix(-seam.kinematics.turn_radius))
        goal, next_state = _goal_with_hysteresis(farther, edge, 0.02, held)
        self.assertEqual(goal[1:], (None, "approach"))
        self.assertIsNone(next_state)

    def test_on_route_place_holds_across_abstention_until_it_is_unusable(self):
        seam = contract(envelope=envelope(0.6, provenance="abstain"))
        graph = replace(seam.graph, places=(place("origin", 0), place("waypoint", 0.5), place("anchor", 1.0)),
                        portals=(portal("origin", "waypoint"), portal("waypoint", "anchor")))
        seam = replace(seam, graph=graph)
        edge = replace(frontier(x=1.5), anchor="anchor")
        held = SubgoalState("edge", "place", place_id="waypoint")
        self.assertEqual(_goal_with_hysteresis(seam, edge, 0.02, held), (((0.5, 0.0), None, "waypoint"), held))
        for released in (
            replace(seam, origin_fix=fix(0.4)),
            replace(seam, graph=replace(graph, portals=(portal("origin", "anchor"),))),
            replace(seam, envelope=envelope()),
        ):
            with self.subTest(seam=released):
                goal, _ = _goal_with_hysteresis(released, edge, 0.02, held)
                self.assertNotEqual(goal[2], "waypoint")
        self.assertIsNone(_held_waypoint(replace(seam, envelope=envelope(0.2)), edge, held, 2.0))

    def test_gap_holds_until_reached_occluded_or_directly_clear(self):
        seam = contract(envelope=envelope(0.6, provenance="abstain"))
        edge = frontier(x=1.5)
        held = SubgoalState("edge", "gap", point=(0.5, 0.0), heading=0.0)
        self.assertEqual(_goal_with_hysteresis(seam, edge, 0.02, held), (((0.5, 0.0), 0.0, "gap"), held))
        for released in (
            replace(seam, origin_fix=fix(0.4)),
            replace(seam, envelope=envelope(0.2)),
            replace(seam, envelope=envelope()),
        ):
            with self.subTest(seam=released):
                _, next_state = _goal_with_hysteresis(released, edge, 0.02, held)
                self.assertNotEqual(next_state, held)

    def test_propose_holds_then_releases_and_resets_on_target_and_plugin_change(self):
        explorer = FrontierExplorer()
        seam = contract()
        other = frontier("other", x=-0.2)
        graph = replace(seam.graph, frontiers=(frontier(x=0.6), other))
        seam = replace(seam, graph=graph)
        shared = {COMMIT_KEY: ExploreCommit("edge", -1, 1, point=(0.0, 0.0))}
        explorer.propose(context(shared, 2, seam, active=mission()))
        self.assertEqual((shared[COMMIT_KEY].direction, shared[COMMIT_KEY].tick), (-1, 1))
        explorer.propose(context(shared, 3, seam))
        self.assertEqual((shared[COMMIT_KEY].direction, shared[COMMIT_KEY].tick), (1, 3))
        explorer.propose(context(shared, 4, seam, active=mission(target="other")))
        self.assertEqual((shared[COMMIT_KEY].target, shared[COMMIT_KEY].direction), ("other", -1))
        self.assertEqual(shared[SUBGOAL_KEY].frontier_id, "other")
        explorer.propose(context(shared, 5, seam, active=mission(phase="home", plugin="homing")))
        self.assertNotIn(COMMIT_KEY, shared)
        self.assertNotIn(SUBGOAL_KEY, shared)
