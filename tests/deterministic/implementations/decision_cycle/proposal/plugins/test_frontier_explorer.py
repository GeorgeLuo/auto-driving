from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.proposal.plugins.frontier_explorer.plugin import goal_for
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, fix, frontier


class FrontierExplorerTests(unittest.TestCase):
    def test_retry_gets_closer_before_turning_to_face_the_view(self):
        seam = contract()
        edge = replace(frontier(x=0.32), facing=pi / 2)
        retry = replace(edge, failed_attempts=1)
        self.assertEqual(goal_for(seam, edge, 0.02), ((0.32, 0.0), pi / 2, "view"))
        self.assertEqual(goal_for(seam, retry, 0.02), ((0.32, 0.0), None, "approach"))
        closer = replace(seam, origin_fix=fix(0.12))
        self.assertEqual(goal_for(closer, retry, 0.02), ((0.32, 0.0), pi / 2, "view"))
