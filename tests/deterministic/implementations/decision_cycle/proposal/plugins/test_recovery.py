from dataclasses import replace
import unittest

from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.recovery.plugin import Recovery
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import RECOVERY
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, fix, frontier, mission


class RecoveryTests(unittest.TestCase):
    def test_blocked_rungs_progress_without_retry_and_escalate_with_backoff(self):
        plugin = Recovery(t_bl_ticks=20)
        active = mission("recover", "recovery")
        seam = contract(origin_fix=fix(0.6))
        edge = replace(frontier(), failed_attempts=2)
        seam = replace(seam, graph=replace(seam.graph, frontiers=(edge,)))
        shared = {}
        rungs = []
        for tick in range(1, 6):
            if tick > 1:
                FILTER.write(shared, FilterOutcome(tick - 1, "rejected", None, None, "blocked"))
            candidate = plugin.propose(context(shared, tick, seam, active=active))
            outcome = RECOVERY.read(shared)
            if outcome.status == "running":
                rungs.append(outcome.rung)
            if tick == 1:
                self.assertLess(candidate.command.throttle, 0)
        self.assertEqual(rungs, ["back_off", "back_off_turn", "unwedge", "retrace"])
        self.assertEqual((outcome.status, outcome.attempts, outcome.blamed), ("escalated", 4, "edge"))
        self.assertEqual(outcome.blacklist_until, 5 + 20 * 4)
        self.assertEqual(candidate.lifecycle, "inactive")

    def test_time_budget_escalates_even_before_a_rung_finishes(self):
        plugin = Recovery(t_rec_max_ticks=1, rung_ticks=10)
        active = mission("recover", "recovery")
        seam, shared = contract(), {}
        plugin.propose(context(shared, 1, seam, active=active))
        plugin.propose(context(shared, 3, seam, active=active))
        outcome = RECOVERY.read(shared)
        self.assertEqual((outcome.status, outcome.attempts, outcome.blamed), ("escalated", 1, "edge"))
