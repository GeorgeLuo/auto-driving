from dataclasses import replace
import math
import unittest

from implementations.decision_cycle.memory.shared.spatial_contract.values import ContactEvent, EpistemicNeed, Progress, RiskBudget
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.homing.plugin import Homing
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, PhaseState, sweep_clear
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY, MissionFsm
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, RECOVERY
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import RecoveryOutcome
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, frontier


class MissionTests(unittest.TestCase):
    def setUp(self):
        self.shared = {}
        self.plugin = MissionFsm(approach_ticks=1, approach_per_reach=0, empty_ticks=1, stall_after=1)

    def decide(self, tick, seam, *, feasible=True):
        if feasible:
            FILTER.write(self.shared, FilterOutcome(tick - 1, "feasible", None, None, "test plan"))
        self.plugin.propose(context(self.shared, tick, seam))
        return MISSION.read(self.shared)

    def test_sweep_clear_uses_static_clearance_with_zero_parallax(self):
        known = envelope(0.14)
        uncertain = replace(known, zero_parallax=(True,) * len(known.bearings))
        self.assertTrue(sweep_clear(contract(envelope=uncertain), MissionConfig()))
        self.assertTrue(sweep_clear(contract(envelope=known), MissionConfig()))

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
        self.assertEqual(self.decide(2, seam, feasible=False).phase, "safe_hold")

    def test_missing_or_wrong_tick_verdict_goes_to_safe_hold_in_moving_phases(self):
        for phase in ("explore", "epistemic_probe", "loop_close", "home", "dock"):
            for frame_index in (None, 1, 3):
                with self.subTest(phase=phase, frame_index=frame_index):
                    self.shared = {STATE_KEY: PhaseState(phase=phase)}
                    if frame_index is not None:
                        FILTER.write(self.shared, FilterOutcome(frame_index, "feasible", None, None, "wrong tick"))
                    self.assertEqual(self.decide(3, contract(), feasible=False).phase, "safe_hold")
                    self.assertEqual(self.shared[STATE_KEY].resume, "explore" if phase == "epistemic_probe" else phase)

    def test_epistemic_probe_rejection_resumes_explore_not_epistemic_probe(self):
        self.shared[STATE_KEY] = PhaseState(phase="epistemic_probe")
        seam = contract()
        seam = replace(seam, graph=replace(seam.graph, frontiers=(frontier(),)))
        FILTER.write(self.shared, FilterOutcome(1, "rejected", None, None, "blocked probe"))
        self.assertEqual(self.decide(2, seam, feasible=False).phase, "safe_hold")
        for tick in (3, 4):
            self.assertEqual(self.decide(tick, seam).phase, "safe_hold")
        self.assertEqual(self.decide(5, seam).phase, "explore")

    def test_safe_hold_resuming_explore_chooses_a_target_at_once(self):
        # An escalated recovery sets its target aside before the hold. Resuming
        # without choosing again would leave an idle explore probing instead.
        self.shared[STATE_KEY] = PhaseState(phase="safe_hold", resume="explore")
        seam = contract()
        seam = replace(seam, graph=replace(seam.graph, frontiers=(frontier(),)))
        for tick in (1, 2):
            self.assertEqual(self.decide(tick, seam).phase, "safe_hold")
        resumed = self.decide(3, seam)
        self.assertEqual((resumed.phase, resumed.target), ("explore", frontier().frontier_id))

    def test_safe_hold_waits_until_the_lower_bound_is_clear(self):
        self.shared[STATE_KEY] = PhaseState(phase="safe_hold")
        uncertain = contract(envelope=envelope(0.24, sigma=0.05))
        uncertain = replace(uncertain, graph=replace(uncertain.graph, frontiers=(frontier(),)))
        for tick in range(1, 5):
            self.assertEqual(self.decide(tick, uncertain).phase, "safe_hold")
        certain = replace(uncertain, envelope=envelope(0.24))
        for tick in (5, 6):
            self.assertEqual(self.decide(tick, certain).phase, "safe_hold")
        self.assertEqual(self.decide(7, certain).phase, "explore")

    def test_safe_hold_resuming_home_waits_for_homing_clearance(self):
        self.shared[STATE_KEY] = PhaseState(phase="safe_hold", resume="home")
        # The exploration bound exceeds clear_tau, but the homing bound falls short.
        uncertain = contract(envelope=envelope(0.30, sigma=0.05))
        for tick in range(1, 5):
            self.assertEqual(self.decide(tick, uncertain).phase, "safe_hold")
        clear = replace(uncertain, envelope=envelope(0.34, sigma=0.05))
        for tick in (5, 6):
            self.assertEqual(self.decide(tick, clear).phase, "safe_hold")
        self.assertEqual(self.decide(7, clear).phase, "home")

    def test_recovery_and_safe_hold_publish_the_resumed_phases_risk_budget(self):
        config = self.plugin.config
        seam = contract(envelope=envelope(0.30, sigma=0.05))
        for phase in ("recover", "safe_hold"):
            for resume, eps in (("explore", config.eps_explore), ("home", config.eps_home), ("dock", config.eps_home)):
                with self.subTest(phase=phase, resume=resume):
                    self.shared[STATE_KEY] = PhaseState(phase=phase, resume=resume)
                    decision = self.decide(1, seam)
                    self.assertEqual((decision.phase, decision.eps), (phase, eps))

    def test_home_and_dock_wait_for_a_valid_recent_ray_registration(self):
        self.plugin = MissionFsm(fix_max_age=2)
        # Home still enters dock only on a fresh ray. Dock stays put on a stale ray or an
        # unanchored graph pose, and leaves when the fix is missing or invalid.
        for bad_fix in (None, replace(fix(), valid=False), replace(fix(), age=3), replace(fix(), source="graph")):
            with self.subTest(phase="home", fix=bad_fix):
                self.shared[STATE_KEY] = PhaseState(phase="home")
                self.assertEqual(self.decide(1, contract(origin_fix=bad_fix)).phase, "home")
                self.assertEqual(self.decide(2, contract(origin_fix=replace(fix(), age=2))).phase, "dock")
        for held in (replace(fix(), age=3), replace(fix(), source="graph")):
            with self.subTest(phase="dock", fix=held):
                self.shared[STATE_KEY] = PhaseState(phase="dock")
                self.assertEqual(self.decide(1, contract(origin_fix=held)).phase, "dock")
                self.assertEqual(self.decide(2, contract(origin_fix=replace(fix(), age=2))).phase, "stop")
        for missing in (None, replace(fix(), valid=False)):
            with self.subTest(phase="dock", fix=missing):
                self.shared[STATE_KEY] = PhaseState(phase="dock")
                self.assertEqual(self.decide(1, contract(origin_fix=missing)).phase, "home")

    def test_dock_does_not_escalate_deliberate_idling_while_the_fix_is_stale(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        seam = contract(origin_fix=replace(fix(), age=3))
        for tick in range(1, 7):
            FILTER.write(self.shared, FilterOutcome(tick - 1, "no_candidate", None, None, "waiting for registration"))
            self.assertEqual(self.decide(tick, seam, feasible=False).phase, "dock")

    def test_dock_resumes_homing_if_it_loses_registration_far_from_the_origin(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        graph_fix = replace(fix(1.1), source="graph")
        self.assertEqual(self.decide(1, contract(origin_fix=graph_fix)).phase, "home")
        self.assertEqual(self.decide(2, contract(origin_fix=fix(0.5))).phase, "dock")

    def test_dock_reacquires_registration_after_losing_it_near_the_origin(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        registered = fix(0.5, heading=2.9)
        self.assertEqual(self.decide(1, contract(origin_fix=registered)).phase, "dock")

        graph_fix = replace(registered, source="graph", age=1)
        self.assertEqual(self.decide(2, contract(origin_fix=graph_fix)).phase, "dock")

        FILTER.write(self.shared, FilterOutcome(2, "no_candidate", None, None, "waiting for registration"))
        seam = contract(origin_fix=replace(graph_fix, age=3))
        # An aged graph pose inside dock_radius + dock_position stays in dock. It is not a home flip.
        self.assertEqual(self.decide(3, seam, feasible=False).phase, "dock")
        candidate = Homing().propose(context(self.shared, 3, seam))
        self.assertEqual(candidate.lifecycle, "fresh")
        self.assertIsNotNone(candidate.command)

        self.assertEqual(self.decide(4, contract(origin_fix=fix(0.4))).phase, "dock")
        self.assertEqual(self.decide(5, contract(origin_fix=fix())).phase, "stop")

    def test_stalled_exploration_serves_an_available_near_field_sweep(self):
        self.shared[STATE_KEY] = PhaseState(phase="explore", target="edge")
        need = EpistemicNeed("parallax_at", "rotational_sweep", 0.0, 1, "moderate_speed", 2, 0.15)
        seam = contract(frame_index=2, needs=(need,), risk=RiskBudget(0, 0, 0, 0.02, 0.02, 0.25),
                        progress=Progress(25, 0.7, 0.01, True))
        decision = self.decide(2, seam)
        self.assertEqual((decision.phase, decision.serving), ("epistemic_probe", need))

    def _idle_probe_seam(self, *, gain=1.0):
        need = EpistemicNeed("parallax_at", "rotational_sweep", math.pi, 1, "moderate_speed", 10 ** 6, 0.15)
        seam = contract(needs=(need,), risk=RiskBudget(0, 0, 0, 0.02, 0.02, 0.25))
        return replace(seam, graph=replace(seam.graph, frontiers=(frontier(gain=gain),)))

    def _idle(self, tick, seam):
        FILTER.write(self.shared, FilterOutcome(tick - 1, "no_candidate", None, None, "no plan"))
        self.plugin.propose(context(self.shared, tick, replace(seam, frame_index=tick)))
        return MISSION.read(self.shared)

    def test_an_unchanged_survey_is_served_once_per_approach_then_recovery_runs(self):
        self.plugin = MissionFsm(approach_ticks=1000, stall_after=1000)
        seam = self._idle_probe_seam()
        self.shared[STATE_KEY] = PhaseState(phase="explore", target="edge", target_budget=1000, since=1)
        phases = [self._idle(2, seam).phase]
        for tick in range(3, 6):
            phases.append(self.decide(tick, replace(seam, frame_index=tick)).phase)
        # The survey ends after its six ticks; then idle explore decisions follow.
        phases += [self._idle(tick, seam).phase for tick in range(6, 15)]
        # One survey, then idle runs to idle_ticks on the same evidence and recovery takes over.
        self.assertEqual(phases[0], "epistemic_probe")
        self.assertEqual(phases.count("epistemic_probe"), phases.index("explore"))
        self.assertNotIn("epistemic_probe", phases[phases.index("explore"):])
        self.assertEqual(phases[-1], "recover")
        self.assertEqual(self.shared[STATE_KEY].target, "edge")

    def test_new_evidence_for_the_approach_permits_a_fresh_survey(self):
        self.plugin = MissionFsm(approach_ticks=1000, stall_after=1000)
        seam = self._idle_probe_seam()
        self.shared[STATE_KEY] = PhaseState(phase="explore", target="edge", target_budget=1000, since=1)
        self.assertEqual(self._idle(2, seam).phase, "epistemic_probe")
        self.shared[STATE_KEY] = replace(self.shared[STATE_KEY], phase="explore", since=3, idle=1)
        self.assertEqual(self._idle(4, seam).phase, "explore")
        changed = self._idle_probe_seam(gain=0.5)
        self.assertEqual(self._idle(5, changed).phase, "epistemic_probe")

    def test_clearance_changed_beyond_sigma_at_the_requested_bearing_permits_a_fresh_survey(self):
        self.plugin = MissionFsm(approach_ticks=1000, stall_after=1000)
        seam = replace(self._idle_probe_seam(), envelope=envelope(3.0, sigma=0.05))
        self.shared[STATE_KEY] = PhaseState(phase="explore", target="edge", target_budget=1000, since=1)
        self.assertEqual(self._idle(2, seam).phase, "epistemic_probe")
        self.shared[STATE_KEY] = replace(self.shared[STATE_KEY], phase="explore", since=3, idle=1)
        # Within the calibrated sigma the evidence is the same, so the survey is not repeated.
        self.assertEqual(self._idle(4, replace(seam, envelope=envelope(2.97, sigma=0.05))).phase, "explore")
        self.assertEqual(self._idle(5, replace(seam, envelope=envelope(2.0, sigma=0.05))).phase, "epistemic_probe")

    def test_an_expired_approach_is_set_aside_on_a_survey_tick_not_surveyed_for(self):
        self.plugin = MissionFsm(approach_ticks=1000, stall_after=1000)
        seam = self._idle_probe_seam()
        self.shared[STATE_KEY] = PhaseState(phase="explore", target="edge", target_budget=2, since=1, idle=1)
        decision = self._idle(3, seam)
        self.assertEqual((decision.abandoned, decision.abandon_kind), ("edge", "approach"))
        self.assertNotEqual(decision.phase, "epistemic_probe")
        self.assertEqual(self.shared[STATE_KEY].surveyed, ())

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

    def test_dock_holds_aged_graph_inside_hysteresis_and_exits_beyond_it(self):
        self.plugin = MissionFsm(fix_max_age=2)
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        held = replace(fix(0.40), source="graph", age=10)
        self.assertEqual(self.decide(1, contract(origin_fix=held)).phase, "dock")
        # No ray anchor was recorded this visit, so a graph pose in the stop box does not stop.
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        boxed = replace(fix(), source="graph", age=10)
        self.assertEqual(self.decide(2, contract(origin_fix=boxed)).phase, "dock")
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        outside = replace(fix(0.80), source="graph", age=1)
        self.assertEqual(self.decide(3, contract(origin_fix=outside)).phase, "home")
