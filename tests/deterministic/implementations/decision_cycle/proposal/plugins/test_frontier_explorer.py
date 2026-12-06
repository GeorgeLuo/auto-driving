from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.proposal.plugins.frontier_explorer.plugin import FrontierExplorer, goal_for
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import context, contract, fix, frontier, mission


class FrontierExplorerTests(unittest.TestCase):
    def test_retry_gets_closer_before_turning_to_face_the_view(self):
        seam = contract()
        edge = replace(frontier(x=0.32), facing=pi / 2)
        retry = replace(edge, failed_attempts=1)
        self.assertEqual(goal_for(seam, edge, 0.02), ((0.32, 0.0), pi / 2, "view"))
        self.assertEqual(goal_for(seam, retry, 0.02), ((0.32, 0.0), None, "approach"))
        closer = replace(seam, origin_fix=fix(0.12))
        self.assertEqual(goal_for(closer, retry, 0.02), ((0.32, 0.0), pi / 2, "view"))

    def test_a_goal_is_kept_across_the_alignment_threshold_until_the_view_moves(self):
        plugin, shared = FrontierExplorer(), {}
        retry = replace(frontier("edge", x=0.32), facing=pi / 2, failed_attempts=1)
        graph = replace(contract().graph, frontiers=(retry,))
        active = mission("explore", "frontier_explorer", target="edge")
        far = plugin.propose(context(shared, 1, contract(graph=graph), active=active))
        self.assertIn("via approach", far.reason)
        # Closer in, the goal alone would turn to face the view; the approach chosen first is kept.
        closer = contract(frame_index=2, graph=graph, origin_fix=fix(0.12))
        self.assertEqual(goal_for(closer, retry, 0.02)[2], "view")
        self.assertIn("via approach", plugin.propose(context(shared, 2, closer, active=active)).reason)
        moved = replace(retry, x=0.33)
        republished = replace(closer, frame_index=3, graph=replace(graph, frontiers=(moved,)))
        self.assertIn("via view", plugin.propose(context(shared, 3, republished, active=active)).reason)
