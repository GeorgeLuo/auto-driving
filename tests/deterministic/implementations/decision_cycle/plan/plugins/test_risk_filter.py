from dataclasses import replace
from statistics import NormalDist
import unittest

from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed, RiskBudget
from implementations.decision_cycle.plan.plugins.risk_filter.plugin import RiskFilter
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    STEP, ZERO_PARALLAX_MARGIN, clear_travel, crosses_zero_parallax, steering_curvature,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, mission


class RiskFilterTests(unittest.TestCase):
    def plan(self, seam, active, speed):
        shared = {}
        ctx = context(shared, 1, seam, active=active)
        candidate = drive(active.active_plugin, ctx, ProposedVehicleCommand(0.0, speed), "test drive", confidence=1)
        plan = RiskFilter().plan(ctx, (candidate,))
        return plan, FILTER.read(shared)

    def test_selects_composes_and_idles_as_the_clearance_bound_shrinks(self):
        for tau, status, verdict, throttle in (
            (1, "selected", "feasible", 0.8),
            (0.13, "composed", "filtered", 0.5),
            (0.04, "idle", "rejected", None),
        ):
            with self.subTest(tau=tau):
                plan, publication = self.plan(contract(envelope=envelope(tau)), mission(), 0.8)
                self.assertEqual((plan.status, publication.status), (status, verdict))
                self.assertEqual(None if plan.command is None else plan.command.throttle, throttle)

    def test_zero_parallax_flag_moderates_speed_without_freezing(self):
        clearance = envelope(1)
        clearance = replace(clearance, zero_parallax=tuple(bearing == 0 for bearing in clearance.bearings))
        active = mission()
        plan, verdict = self.plan(contract(envelope=clearance), active, 0.8)
        self.assertEqual(verdict.status, "filtered")
        self.assertLessEqual(plan.command.throttle, RiskFilter().zero_parallax_cap)
        self.assertGreater(plan.command.throttle, active.creep_speed)

    def test_sweep_requires_matching_need_unused_allowance_and_creep(self):
        need = EpistemicNeed("parallax_at", "rotational_sweep", 0, 1, "moderate_speed", 1, 0.15)
        risk = RiskBudget(0, 0, 0, 0.02, 0.02, 0.25)
        seam = contract(envelope=envelope(0.0, provenance="abstain"), needs=(need,), risk=risk)
        active = replace(mission(), serving=need)
        cases = (
            (seam, active, 0.15, "feasible"),
            (seam, mission(), 0.15, "rejected"),
            (replace(seam, needs=()), active, 0.15, "rejected"),
            (replace(seam, risk=replace(risk, probe_rate=0.005)), active, 0.15, "rejected"),
            (replace(seam, envelope=envelope(0.0)), active, 0.15, "rejected"),
            (seam, active, 0.16, "rejected"),
        )
        for index, (contract_input, mission_input, speed, expected) in enumerate(cases):
            with self.subTest(case=index):
                _, verdict = self.plan(contract_input, mission_input, speed)
                self.assertEqual(verdict.status, expected)

    def test_only_zero_throttle_passes_without_kinematics(self):
        for speed in (-0.15, 0.15, 1e-10, 0.0):
            with self.subTest(speed=speed):
                plan, verdict = self.plan(contract(kinematics=None), mission(), speed)
                if speed:
                    self.assertEqual((plan.status, plan.command, verdict.status, verdict.barrier),
                                     ("idle", None, "rejected", None))
                else:
                    self.assertEqual((plan.status, plan.command.throttle, verdict.status),
                                     ("selected", 0.0, "feasible"))

    def test_open_floor_throttle_is_not_capped_by_short_query_horizon(self):
        plan, verdict = self.plan(contract(envelope=envelope(2.0)), mission(), 0.85)
        self.assertEqual((plan.status, verdict.status), ("selected", "feasible"))
        self.assertAlmostEqual(plan.command.throttle, 0.85)

    def test_one_step_zero_parallax_bound_keeps_the_creep_floor(self):
        """bound 0.05 < ZERO_PARALLAX_MARGIN 0.06 used to filter a dock arc to 0.

        clear_travel quantizes by STEP. Clearance that admits 0.05 and refuses
        0.10 yields bound 0.05. The R04-1 dock branch then took
        max(0, (bound - margin) / reaction) = 0 and returned filtered at 0.0,
        including a dock request already below creep_speed. The floor is
        mission.creep_speed whenever bound > 0, in every phase.
        """
        clearance = envelope(0.08)
        clearance = replace(clearance, zero_parallax=tuple(bearing == 0.0 for bearing in clearance.bearings))
        seam = contract(envelope=clearance)
        dock = mission("dock", "homing", target=None)
        command = ProposedVehicleCommand(0.0, 0.8)
        filt = RiskFilter()
        reaction = seam.kinematics.lag + filt.horizon_s
        stopping = abs(command.throttle) * reaction
        curvature = steering_curvature(command.steering, seam.kinematics)
        need = max(stopping + ZERO_PARALLAX_MARGIN + STEP, 2 * STEP)
        bound, _ = clear_travel(
            seam.envelope, curvature, 1, length=need,
            z_score=NormalDist().inv_cdf(1.0 - dock.eps), margin=filt.margin,
        )
        self.assertEqual(bound, 0.05)
        self.assertLess(bound, ZERO_PARALLAX_MARGIN)
        self.assertTrue(crosses_zero_parallax(seam.envelope, curvature, 1, min(stopping, bound)))
        self.assertEqual(max(0.0, (bound - ZERO_PARALLAX_MARGIN) / reaction), 0.0)

        fast, fast_verdict = self.plan(seam, dock, 0.8)
        explore, _ = self.plan(seam, mission(), 0.8)
        self.assertEqual(fast_verdict.status, "filtered")
        self.assertGreaterEqual(abs(fast.command.throttle), dock.creep_speed)
        self.assertNotEqual(fast.command.throttle, 0.0)
        self.assertAlmostEqual(fast.command.throttle, explore.command.throttle)
        self.assertAlmostEqual(fast.command.throttle, dock.creep_speed)

        slow, slow_verdict = self.plan(seam, dock, 0.10)
        self.assertEqual((slow.status, slow_verdict.status, slow.command.throttle), ("selected", "feasible", 0.10))
