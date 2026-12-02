from dataclasses import replace
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import ContactEvent, Progress
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import MissionFsm
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, RECOVERY
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import RecoveryOutcome
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, fix, frontier


class MissionTests(unittest.TestCase):
    def setUp(self):
        self.shared = {}
        self.plugin = MissionFsm(approach_ticks=1, approach_per_reach=0, empty_ticks=1, stall_after=1)

    def decide(self, tick, seam):
        self.plugin.propose(context(self.shared, tick, seam))
        return MISSION.read(self.shared)

    def test_cold_start_waits_for_calibration_then_explores_and_docks_when_done(self):
        seam = contract(origin_fix=fix(0.3))
        phases = [
            self.decide(1, replace(seam, kinematics=None)).phase,
            self.decide(2, seam).phase,
            self.decide(3, seam).phase,
            self.decide(4, seam).phase,
            self.decide(5, replace(seam, origin_fix=fix(heading=0.6))).phase,
            self.decide(6, replace(seam, origin_fix=fix())).phase,
        ]
        self.assertEqual(phases, ["cold_start", "explore", "home", "dock", "dock", "stop"])

    def test_expired_approach_is_reported_once_while_publishing_the_next_target(self):
        seam = contract()
        seam = replace(seam, graph=replace(seam.graph, frontiers=(frontier(gain=2), frontier("next"))))
        self.decide(1, seam)
        self.assertEqual(self.decide(2, seam).target, "edge")
        self.assertIsNone(self.decide(3, seam).abandoned)
        reported = self.decide(4, seam)
        self.assertEqual(reported.abandoned, "edge")
        self.assertEqual(reported.target, "next")
        self.assertEqual(reported.active_plugin, "frontier_explorer")
        self.assertIsNone(self.decide(5, seam).abandoned)

    def test_arrival_only_abandons_a_frontier_still_open(self):
        for status, abandoned in (("open", "edge"), ("closed", None)):
            with self.subTest(status=status):
                self.shared.clear()
                seam = contract()
                edge = frontier()
                graph = replace(seam.graph, frontiers=(edge, frontier("next", x=1.5)))
                self.decide(1, replace(seam, graph=graph))
                self.decide(2, replace(seam, graph=graph))
                graph = replace(graph, frontiers=(replace(edge, status=status), graph.frontiers[1]))
                reached = self.decide(3, replace(seam, graph=graph, origin_fix=fix(1)))
                self.assertEqual((reached.abandoned, reached.target), (abandoned, "next"))

    def test_utility_switch_does_not_abandon_old_target(self):
        seam = contract()
        competing = frontier("next", gain=0.25)
        graph = replace(seam.graph, frontiers=(frontier(), competing))
        self.decide(1, replace(seam, graph=graph))
        self.assertEqual(self.decide(2, replace(seam, graph=graph)).target, "edge")
        graph = replace(graph, frontiers=(frontier(), replace(competing, expected_gain=10)))
        switched = self.decide(3, replace(seam, graph=graph))
        self.assertEqual(switched.target, "next")
        self.assertIsNone(switched.abandoned)

    def test_rejection_goes_to_safe_hold(self):
        seam = contract()
        self.decide(1, seam)
        FILTER.write(self.shared, FilterOutcome(1, "rejected", -0.1, None, "blocked"))
        self.assertEqual(self.decide(2, seam).phase, "safe_hold")

    def test_fresh_contact_goes_to_recovery(self):
        seam = contract()
        self.decide(1, seam)
        event = ContactEvent("hit", 2, "confirmed", "bump", 0, 0.2, 1, None, False, 1)
        self.assertEqual(self.decide(2, replace(seam, contact_events=(event,))).phase, "recover")

    def test_stalled_approach_is_reported_after_successful_recovery_only(self):
        self.plugin = MissionFsm(approach_ticks=100, stall_after=1)
        for outcome, phase, abandoned in (("recovered", "explore", "edge"), ("escalated", "safe_hold", None)):
            with self.subTest(outcome=outcome):
                self.shared.clear()
                seam = contract()
                graph = replace(seam.graph, frontiers=(frontier(gain=2), frontier("next")))
                seam = replace(seam, graph=graph)
                self.decide(1, seam)
                self.decide(2, seam)
                stalled = replace(seam, progress=Progress(25, 0.7, 0.01, True))
                recovery = self.decide(3, stalled)
                self.assertEqual((recovery.phase, recovery.target), ("recover", "edge"))
                self.assertIsNone(recovery.abandoned)
                RECOVERY.write(self.shared, RecoveryOutcome("ep-3", outcome, "back_off", 1, "edge", None))
                resumed = self.decide(4, seam)
                self.assertEqual((resumed.phase, resumed.abandoned), (phase, abandoned))
                if outcome == "recovered":
                    self.assertEqual(resumed.target, "next")
                    self.assertIsNone(resumed.active_plugin)
                    after_handoff = self.decide(5, seam)
                    self.assertEqual(after_handoff.active_plugin, "frontier_explorer")
                    self.assertIsNone(after_handoff.abandoned)
