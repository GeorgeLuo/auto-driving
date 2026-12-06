from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.recovery.plugin import EPISODE_KEY, HOLD_KEY, Recovery
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import RECOVERY
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, frontier, mission


class RecoveryTests(unittest.TestCase):
    def test_safe_hold_latches_sweep_side_across_ticks(self):
        plugin, shared = Recovery(), {}
        active = mission("safe_hold", "recovery")
        clear = envelope(1.0)
        left = replace(clear, tau=tuple(2.0 if angle > 0 else 1.0 for angle in clear.bearings))
        right = replace(clear, tau=tuple(2.0 if angle < 0 else 1.0 for angle in clear.bearings))
        forward = EpistemicNeed("parallax_at", "rotational_sweep", 0.0, 1.0, "moderate_speed", 2, 0.15)
        first = plugin.propose(context(shared, 1, contract(envelope=left), active=replace(active, serving=forward)))
        reverse = replace(forward, bearing=pi)
        second = plugin.propose(context(shared, 2, contract(envelope=right), active=replace(active, serving=reverse)))
        self.assertLess(first.command.steering * first.command.throttle, 0)
        self.assertLess(second.command.steering * second.command.throttle, 0)
        self.assertEqual(shared[HOLD_KEY].side, 1)
        plugin.propose(context(shared, 3, contract(envelope=right), active=mission()))
        self.assertNotIn(HOLD_KEY, shared)

    def test_retreat_with_uncertain_clearance_does_not_end_recovery(self):
        plugin, shared = Recovery(), {}
        active = mission("recover", "recovery")
        seam = contract(envelope=envelope(0.25, sigma=0.05))
        plugin.propose(context(shared, 1, seam, active=active))
        plugin.propose(context(shared, 2, replace(seam, origin_fix=fix(0.3)), active=active))
        outcome = RECOVERY.read(shared)
        self.assertEqual((outcome.status, outcome.rung), ("running", "back_off_turn"))

    def test_back_off_turn_finishes_both_legs_and_retrace_reaches_last_safe_place(self):
        plugin, shared = Recovery(rung_ticks=8), {}
        active = mission("recover", "recovery")
        seam = contract(origin_fix=fix(0.7))
        plugin.propose(context(shared, 1, seam, active=active))
        FILTER.write(shared, FilterOutcome(1, "rejected", None, None, "blocked"))
        plugin.propose(context(shared, 2, seam, active=active))
        moved = replace(seam, origin_fix=fix(0.4))
        reverse = plugin.propose(context(shared, 5, moved, active=active))
        turn = plugin.propose(context(shared, 6, moved, active=active))
        self.assertLess(reverse.command.throttle, 0)
        self.assertGreater(turn.command.throttle, 0)
        plugin.propose(context(shared, 10, moved, active=active))
        self.assertEqual(RECOVERY.read(shared).status, "recovered")

        # Fail the first three rungs, then retrace more than back_off_tau.
        shared.clear()
        for tick in range(1, 5):
            FILTER.write(shared, FilterOutcome(tick - 1, "rejected", None, None, "blocked"))
            plugin.propose(context(shared, tick, seam, active=active))
        candidate = plugin.propose(context(shared, 5, moved, active=active))
        outcome = RECOVERY.read(shared)
        self.assertEqual((outcome.status, outcome.rung), ("running", "retrace"))
        self.assertLess(candidate.command.throttle, 0)
        plugin.propose(context(shared, 6, replace(seam, origin_fix=fix()), active=active))
        self.assertEqual(RECOVERY.read(shared).status, "recovered")

    def test_heading_sector_changes_admit_six_unique_attempts(self):
        plugin, shared = Recovery(n_max=6), {}
        active = mission("recover", "recovery")
        for tick in range(1, 8):
            FILTER.write(shared, FilterOutcome(tick - 1, "rejected", None, None, "blocked"))
            seam = contract(origin_fix=fix(0.6, heading=(tick - 0.5) * pi / 4))
            plugin.propose(context(shared, tick, seam, active=active))
            outcome = RECOVERY.read(shared)
            self.assertEqual(outcome.attempts, min(tick, 6))
            self.assertEqual(outcome.status, "running" if tick <= 6 else "escalated")
        self.assertEqual(shared[EPISODE_KEY].tried, frozenset((0, sector) for sector in range(6)))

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

    def test_safe_hold_sweep_prefers_mobile_escape_arc(self):
        from tests.deterministic.implementations.decision_cycle.spatial_fixtures import envelope
        plugin = Recovery()
        # Tightly blocked right in front (0 deg) and left (+15 deg), open on the right (-90 deg).
        base = envelope(1.0)
        tau = [0.01 if abs(b) < 0.6 else 1.0 for b in base.bearings]
        blocked = replace(base, tau=tuple(tau))
        active = mission("safe_hold", "recovery", target=None)
        candidate = plugin.propose(context({}, 1, contract(envelope=blocked), active=active))
        self.assertEqual(candidate.lifecycle, "fresh")
        self.assertNotEqual(candidate.command.throttle, 0.0)

    def test_safe_hold_moves_on_a_clear_arc_before_probing_a_survey(self):
        behind = EpistemicNeed("parallax_at", "rotational_sweep", pi, 1.0, "moderate_speed", 2, 0.15)
        active = mission("safe_hold", "recovery", target=None)
        base = envelope(1.0)
        open_ahead = replace(base, tau=tuple(1.0 if abs(b) < pi / 2 else 0.0 for b in base.bearings))
        candidate = Recovery().propose(context({}, 1, contract(envelope=open_ahead), active=replace(active, serving=behind)))
        self.assertGreater(candidate.command.throttle, 0.0)
        # With no arc that moves, the hold still probes toward the survey.
        closed = replace(base, tau=(0.0,) * len(base.bearings))
        candidate = Recovery().propose(context({}, 1, contract(envelope=closed), active=replace(active, serving=behind)))
        self.assertLess(candidate.command.throttle, 0.0)
