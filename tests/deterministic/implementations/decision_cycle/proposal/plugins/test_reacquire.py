"""Dock ray reacquisition: one return to the last ray pose, one different approach, then exhaustion."""

from dataclasses import replace
import math
import unittest

from autonomy.decision_cycle.action.publication import CONTROL_APPLICATIONS_KEY
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication

from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.homing.ledger import LEDGER_KEY
from implementations.decision_cycle.proposal.plugins.homing.plugin import (
    DOCK_KEY, PENDING_KEY, REACQUIRE_KEY, DockCommit, DockPlan, Episode, Homing, Pending,
)
from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, PhaseState, advance
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY, MissionFsm
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import Arc, Capture, commit_dwell_ticks
from implementations.decision_cycle.proposal.shared.traversal_strategy.graph_guard import GraphAnchor, Pose2, exhausted
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import REACQUIRE
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Reacquisition
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import publish, staged, contract, context, envelope, fix, mission

DOCK = mission("dock", "homing", target=None)
HOME = mission("home", "homing", target=None)


def graph(x, z=0.0, heading=0.0, age=10):
    return replace(fix(x, z, heading), source="graph", age=age)


class EpisodeTests(unittest.TestCase):
    def test_only_an_age0_valid_ray_inside_the_dock_radius_is_recorded(self):
        plugin = Homing()
        for pose, recorded in ((fix(0.3), True), (replace(fix(0.3), age=1), False), (graph(0.3), False),
                               (replace(fix(0.3), valid=False), False), (fix(0.9), False)):
            with self.subTest(pose=pose):
                shared = {}
                plugin.propose(context(shared, 1, contract(origin_fix=pose), active=HOME))
                episode = shared.get(REACQUIRE_KEY)
                self.assertEqual(episode is not None and episode.anchor == pose, recorded)

    def test_graph_only_dock_without_capture_returns_to_the_ray_pose(self):
        plugin = Homing()
        anchor = fix(0.5, 0.2, 1.8)
        shared = {REACQUIRE_KEY: Episode(anchor=anchor), DOCK_KEY: DockCommit(direction=1, tick=0)}
        # Heading 2.0 rad: no arc or two-leg setup reaches the 0.35 rad heading box.
        candidate = plugin.propose(context(shared, 5, contract(origin_fix=graph(0.6, 0.3, 2.0)), active=DOCK))
        self.assertIsNotNone(candidate.command)
        self.assertIn("return to last ray pose", candidate.reason)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "returning")
        self.assertEqual(shared[REACQUIRE_KEY].tried, 1)
        self.assertEqual(REACQUIRE.read(shared), Reacquisition(5, "returning", 0))

    def test_short_graph_dropout_keeps_the_existing_path(self):
        plugin = Homing()
        # At the measured 5-frame interval one committed dock leg lasts commit_dwell_ticks(0.4, 5/60) = 3 ticks.
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5, 0.2, 1.8)), DOCK_KEY: DockCommit(direction=1, tick=0),
                  STATE_KEY: PhaseState(phase="dock", dt_s=5.0 / 60.0)}
        self.assertEqual(commit_dwell_ticks(plugin.docking.cruise, 5.0 / 60.0), 3)
        candidate = plugin.propose(context(shared, 5, contract(origin_fix=graph(0.6, 0.3, 2.0, age=3)), active=DOCK))
        self.assertNotIn("return to last ray pose", candidate.reason)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "idle")

    def test_a_new_age0_ray_during_the_return_counts_once_and_ends_the_attempt(self):
        plugin = Homing()
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5), stage="returning", tried=1)}
        plugin.propose(context(shared, 6, contract(origin_fix=fix(0.4)), active=HOME))
        self.assertEqual(shared[REACQUIRE_KEY].stage, "idle")
        self.assertEqual(shared[REACQUIRE_KEY].reacquired, 1)
        self.assertEqual(shared[REACQUIRE_KEY].anchor, fix(0.4))
        plugin.propose(context(shared, 7, contract(origin_fix=fix(0.35)), active=HOME))
        self.assertEqual(shared[REACQUIRE_KEY].reacquired, 1)

    def test_arrival_without_a_ray_commits_the_other_direction_then_exhausts_once(self):
        plugin = Homing()
        anchor = graph(0.6, 0.3, 2.0)
        shared = {REACQUIRE_KEY: Episode(anchor=replace(anchor, source="ray_registration", age=0), stage="returning",
                                         tried=1), DOCK_KEY: DockCommit(direction=1, tick=0)}
        arrived = plugin.propose(context(shared, 5, contract(origin_fix=anchor), active=DOCK))
        # The approach is staged with the command that drives it, not the one that lost the ray ...
        self.assertEqual(shared[REACQUIRE_KEY].stage, "returning")
        self.assertEqual((shared[PENDING_KEY].episode.stage, shared[PENDING_KEY].episode.approach), ("approach", -1))
        self.assertEqual(staged(shared).direction, -1)
        self.assertLess(arrived.command.throttle, 0.0)
        self.assertIn("different approach", arrived.reason)
        # ... and confirmed once that command's own application is credited.
        publish(shared, arrived)
        plugin.propose(context(shared, 6, contract(origin_fix=anchor), active=DOCK))
        self.assertEqual((shared[REACQUIRE_KEY].stage, shared[REACQUIRE_KEY].approach), ("approach", -1))
        # The different approach ends when its direction is released without a ray or a capture.
        shared[DOCK_KEY] = DockCommit(direction=1, tick=6)
        shared[PENDING_KEY] = Pending()
        exhausted = plugin.propose(context(shared, 9, contract(origin_fix=anchor), active=DOCK))
        self.assertIsNone(exhausted.command)
        self.assertEqual(REACQUIRE.read(shared), Reacquisition(9, "exhausted", 0))
        self.assertEqual(shared[REACQUIRE_KEY].stage, "spent")
        plugin.propose(context(shared, 10, contract(origin_fix=anchor), active=DOCK))
        self.assertEqual(REACQUIRE.read(shared).status, "idle")

    def test_a_capture_planned_in_the_other_direction_is_not_a_released_approach(self):
        plugin = Homing()
        anchor = graph(0.6, 0.3, 2.0)
        capture = Capture(Arc(0.0, 1, 0.3, (0.3, 0.0, 0.0)), 0.3, 0.2, (0.3, 0.0, 0.0), "capture")
        for leg, stage in ((capture, "approach"), (None, "spent")):
            with self.subTest(leg=leg):
                shared = {REACQUIRE_KEY: Episode(anchor=replace(anchor, source="ray_registration", age=0),
                                                 stage="approach", tried=1, approach=-1),
                          DOCK_KEY: DockCommit(direction=1, tick=6, leg=leg)}
                plugin.propose(context(shared, 9, contract(origin_fix=anchor), active=DOCK))
                self.assertEqual(shared[REACQUIRE_KEY].stage, stage)

    def test_blocked_return_is_exhaustion(self):
        plugin = Homing()
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5, 0.2, 1.8)), DOCK_KEY: DockCommit(direction=1, tick=0)}
        blocked = contract(origin_fix=graph(0.6, 0.3, 2.0), envelope=envelope(0.0))
        candidate = plugin.propose(context(shared, 5, blocked, active=DOCK))
        self.assertIsNone(candidate.command)
        self.assertEqual(REACQUIRE.read(shared).status, "exhausted")
        self.assertEqual(shared[REACQUIRE_KEY].stage, "spent")

    def test_episode_latches_through_home_and_clears_on_stop_and_exploration(self):
        plugin = Homing()
        for active, kept in ((HOME, True), (mission("recover", "recovery", target=None), True),
                             (mission("stop", "homing", target=None), False), (mission("explore"), False)):
            with self.subTest(phase=active.phase):
                shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5), stage="returning")}
                plugin.propose(context(shared, 3, contract(origin_fix=graph(0.9)), active=active))
                self.assertEqual(REACQUIRE_KEY in shared, kept)


class ExhaustedAnchorTests(unittest.TestCase):
    """Graph-only dock where a terminal leg is found: the anchor's certificate decides who drives."""

    def _propose(self, guard):
        plugin = Homing()
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5, 0.2, 1.8)), DOCK_KEY: DockCommit(direction=-1, tick=0),
                  STATE_KEY: PhaseState(phase="dock", dt_s=5.0 / 60.0, guard=guard)}
        candidate = plugin.propose(context(shared, 5, contract(origin_fix=graph(0.3)), active=DOCK))
        return candidate, shared

    def test_a_still_certifiable_anchor_keeps_the_dock_leg(self):
        ray = Pose2(0.0, 0.0, 0.0)
        candidate, shared = self._propose(GraphAnchor(ray=ray, envelope0=None, k=10, length=0.1, turn=0.2,
                                                      previous=ray))
        self.assertNotIn("return to last ray pose", candidate.reason)
        self.assertIsNotNone(staged(shared).leg)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "idle")

    def test_an_exhausted_anchor_yields_to_the_return_and_drops_the_displaced_leg(self):
        ray = Pose2(0.0, 0.0, 0.0)
        candidate, shared = self._propose(GraphAnchor(ray=ray, envelope0=None, k=32, length=0.594378,
                                                      turn=1.810895, previous=ray))
        self.assertIn("return to last ray pose", candidate.reason)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "returning")
        self.assertEqual(staged(shared), DockCommit(tick=5))


class PlanningCommitmentTests(unittest.TestCase):
    """Dock candidates are planned without side effects; only the selected proposal is staged."""

    def test_dock_planning_writes_nothing_and_is_order_independent(self):
        plugin = Homing()
        seam = contract(origin_fix=graph(0.6, 0.3, 2.0))
        held = DockCommit(direction=1, tick=0, ox=0.01, oz=0.0, oh=0.0)
        shared = {DOCK_KEY: held}
        ctx = context(shared, 5, seam, active=DOCK)
        starts = (held, replace(held, direction=-1, tick=5, travel=0.0))

        def run(order):
            return [plugin._dock(ctx, seam, (0.0, 0.0), 0.0, commit=start, dt=5.0 / 60.0,
                                 travel_pose=seam.origin_fix, measurement=seam.origin_fix) for start in order]

        forward, backward = run(starts), run(starts[::-1])
        self.assertEqual(forward, backward[::-1])
        self.assertIs(shared[DOCK_KEY], held)
        self.assertNotIn(PENDING_KEY, shared)

    def test_a_discarded_different_approach_stages_nothing_and_keeps_no_offset(self):
        rows = LiveExhaustionTests()._visit([fix(0.3)] + LiveExhaustionTests._zigzag(10, step=0.1, turn=0.15))
        exhausted_row = next(row for row in rows if row[3] == "no clear arc toward reacquisition exhausted")
        self.assertEqual(exhausted_row[4], DockCommit(tick=exhausted_row[0]))


class InBoxContinuationTests(unittest.TestCase):
    """A graph-only dock inside the nominal box keeps an inward approach while the live distance falls."""

    def _propose(self, pose, commit, *, guard=None):
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.3, 0.1, 0.3)), DOCK_KEY: commit,
                  STATE_KEY: PhaseState(phase="dock", dt_s=5.0 / 60.0, guard=guard)}
        candidate = Homing().propose(context(shared, 5, contract(origin_fix=pose), active=DOCK))
        return candidate, shared

    def test_an_inward_leg_in_the_box_continues_instead_of_reversing_to_the_ray_pose(self):
        candidate, shared = self._propose(graph(-0.1), DockCommit(direction=1, tick=0))
        self.assertEqual(candidate.reason, "dock: in-box continuation")
        self.assertGreater(candidate.command.throttle, 0.0)
        self.assertAlmostEqual(staged(shared).near, 0.1)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "idle")

    def test_an_outward_leg_lost_progress_or_a_pose_outside_the_box_falls_back(self):
        for pose, near in ((graph(0.1), None), (graph(-0.1), 0.102), (graph(-0.1, 0.0, 0.5), None)):
            with self.subTest(pose=pose, near=near):
                candidate, shared = self._propose(pose, DockCommit(direction=1, tick=0, near=near))
                self.assertNotEqual(candidate.reason, "dock: in-box continuation")
                self.assertIsNone(staged(shared).near)

    def test_the_last_direction_is_searched_when_the_ordinary_choice_turns_away(self):
        plugin = Homing()
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.3, 0.1, 0.3)), STATE_KEY: PhaseState(phase="dock", dt_s=5.0 / 60.0)}
        seam = contract(origin_fix=graph(-0.1))
        ctx = context(shared, 5, seam, active=DOCK)
        commit = DockCommit(direction=1, tick=0)
        away = DockPlan(ProposedVehicleCommand(steering=0.0, throttle=-0.3), DockCommit(direction=-1, tick=5), False)
        searched = []

        def plan(start):
            searched.append(start)
            return DockPlan(ProposedVehicleCommand(steering=0.0, throttle=0.2), replace(start, x=-0.1, z=0.0), False)

        command, reason, _, staged = plugin._select(ctx, seam, 0.02, Episode(anchor=fix(0.3, 0.1, 0.3)),
                                                    commit=commit, ordinary=away, plan=plan, dt=5.0 / 60.0)
        self.assertEqual(reason, "in-box continuation")
        self.assertGreater(command.throttle, 0.0)
        self.assertEqual((searched[0].direction, searched[0].tick), (1, 5))
        self.assertEqual((staged.direction, staged.near), (1, 0.1))

    def test_an_exhausted_anchor_only_finishes_a_continuation_in_progress(self):
        ray = Pose2(0.0, 0.0, 0.0)
        spent = GraphAnchor(ray=ray, envelope0=None, k=32, length=0.594378, turn=1.810895, previous=ray)
        self.assertTrue(exhausted(spent))
        fresh, _ = self._propose(graph(-0.1), DockCommit(direction=1, tick=0), guard=spent)
        self.assertNotEqual(fresh.reason, "dock: in-box continuation")
        going, shared = self._propose(graph(-0.1), DockCommit(direction=1, tick=0, near=0.12), guard=spent)
        self.assertEqual(going.reason, "dock: in-box continuation")
        self.assertAlmostEqual(staged(shared).near, 0.1)


FEASIBLE = FilterOutcome(9, "feasible", None, None, "test plan")


class MissionExhaustionTests(unittest.TestCase):
    def test_fresh_exhaustion_enters_recovery_resuming_home_and_stale_is_ignored(self):
        config = MissionConfig()
        seam = contract(frame_index=10, origin_fix=graph(0.3))
        state = PhaseState(phase="dock", since=1)
        entered = advance(state, seam, FEASIBLE, None, config, tick=10, reacquire=Reacquisition(9, "exhausted"))
        self.assertEqual((entered.phase, entered.resume), ("recover", "home"))
        stale = advance(state, seam, FEASIBLE, None, config, tick=10, reacquire=Reacquisition(7, "exhausted"))
        self.assertNotEqual(stale.phase, "recover")
        returning = advance(state, seam, FEASIBLE, None, config, tick=10, reacquire=Reacquisition(9, "returning"))
        self.assertNotEqual(returning.phase, "recover")

    def test_a_stop_decided_on_the_same_tick_outranks_exhaustion(self):
        config = MissionConfig()
        boxed = contract(frame_index=10, origin_fix=fix(0.05))
        state = PhaseState(phase="dock", since=1)
        stopped = advance(state, boxed, FEASIBLE, None, config, tick=10, reacquire=Reacquisition(9, "exhausted"))
        self.assertEqual(stopped.phase, "stop")
        rejected = advance(state, contract(frame_index=10, origin_fix=graph(0.3)), None, None, config, tick=10,
                           reacquire=Reacquisition(9, "exhausted"))
        self.assertEqual(rejected.phase, "safe_hold")


class LiveExhaustionTests(unittest.TestCase):
    """MissionFsm and Homing alternate on one shared memory, as in the decision cycle.

    An age-0 ray arms both the FSM stop anchor and the homing episode. Graph poses then zigzag
    outside the stop box; their ages count up from 1, so the first ticks are a short dropout.
    """

    STEP_MS = 83  # about the 5-frame decision interval

    @staticmethod
    def _zigzag(count, *, step, turn):
        return [graph(0.3 + step * (i % 2), 0.0, turn * (1 if i % 2 else -1), age=i + 1) for i in range(count)]

    def _visit(self, poses):
        shared = {STATE_KEY: PhaseState(phase="dock")}
        fsm, homing = MissionFsm(), Homing()
        rows = []
        for tick, pose in enumerate(poses, start=1):
            seam = contract(frame_index=tick, timestamp_ms=1000 + tick * self.STEP_MS, origin_fix=pose,
                            envelope_pose=replace(pose, source="graph", age=0))
            FILTER.write(shared, FilterOutcome(tick - 1, "feasible", None, None, "test plan"))
            fsm.propose(context(shared, tick, seam))
            state = shared[STATE_KEY]
            candidate = homing.propose(context(shared, tick, seam))
            pending = shared.get(PENDING_KEY)
            rows.append((tick, pose, state, candidate.reason, None if pending is None else pending.commit))
            publish(shared, candidate)  # the host applies the selected proposal before the next decision
        return rows

    def test_a_short_dropout_and_a_certifiable_anchor_keep_the_dock_leg(self):
        rows = self._visit([fix(0.3)] + self._zigzag(12, step=0.01, turn=0.05))
        dwell = commit_dwell_ticks(Homing().docking.cruise, rows[1][2].dt_s)
        self.assertLess(dwell, rows[-1][1].age)  # the visit runs past the short dropout
        for tick, pose, state, reason, commit in rows[1:]:
            with self.subTest(tick=tick, age=pose.age):
                self.assertEqual(state.phase, "dock")
                self.assertFalse(exhausted(state.guard))
                self.assertEqual(reason, "dock: origin")
                self.assertIsNotNone(commit.leg)

    def test_the_return_starts_on_the_first_tick_the_live_anchor_is_exhausted(self):
        rows = self._visit([fix(0.3, 0.25)] + self._zigzag(12, step=0.1, turn=0.15))
        first = next(tick for tick, _, state, _, _ in rows if exhausted(state.guard))
        dwell = commit_dwell_ticks(Homing().docking.cruise, rows[1][2].dt_s)
        self.assertGreater(rows[first - 1][1].age, dwell)  # past the short dropout
        for tick, pose, state, reason, commit in rows[1:]:
            with self.subTest(tick=tick, age=pose.age):
                self.assertEqual(state.phase, "dock")
                self.assertEqual(reason == "dock: return to last ray pose", tick >= first)
                if tick >= first:
                    self.assertEqual(commit, DockCommit(tick=tick))  # the displaced dock leg is dropped

    def test_a_fresh_ray_in_the_box_during_the_return_stops(self):
        rows = self._visit([fix(0.3, 0.25)] + self._zigzag(12, step=0.1, turn=0.15) + [fix(0.05)])
        self.assertEqual(rows[-2][3], "dock: return to last ray pose")
        self.assertEqual(rows[-1][2].phase, "stop")

    def test_arrival_then_a_released_approach_enters_recovery_resuming_home(self):
        rows = self._visit([fix(0.3)] + self._zigzag(12, step=0.1, turn=0.15))
        reasons = [reason for _, _, _, reason, _ in rows]
        gave_up = reasons.index("no clear arc toward reacquisition exhausted") + 1
        self.assertEqual([state.phase for _, _, state, _, _ in rows[gave_up - 1:gave_up + 1]], ["dock", "recover"])
        self.assertEqual(rows[gave_up][2].resume, "home")

    def test_arrival_without_a_leg_that_drives_the_other_way_is_exhaustion(self):
        rows = self._visit([fix(0.3)] + self._zigzag(10, step=0.1, turn=0.15))
        # Tick 9 arrives at the ray pose; no forward leg is found there, so no approach is credited.
        exhausted = next(row for row in rows if row[3] == "no clear arc toward reacquisition exhausted")
        self.assertEqual(exhausted[0], 9)
        self.assertEqual(exhausted[4].direction, 0)
        self.assertEqual(rows[-1][2].phase, "recover")

    def test_a_valid_stop_on_the_tick_after_exhaustion_outranks_recovery(self):
        rows = self._visit([fix(0.3)] + self._zigzag(8, step=0.1, turn=0.15) + [fix(0.05)])
        self.assertEqual(rows[-2][3], "no clear arc toward reacquisition exhausted")
        self.assertEqual(rows[-1][2].phase, "stop")


if __name__ == "__main__":
    unittest.main()


def credit_transition(variant):
    """One staged different approach, the application the host publishes for ``variant``, and the next state.

    Returns ``(outcome, proposed, confirmed commit, confirmed episode)`` after the next decision consumed it.
    """
    plugin = Homing()
    anchor = graph(0.6, 0.3, 2.0)
    held = DockCommit(direction=1, tick=0)
    shared = {REACQUIRE_KEY: Episode(anchor=replace(anchor, source="ray_registration", age=0), stage="returning",
                                     tried=1), DOCK_KEY: held}
    arrived = plugin.propose(context(shared, 5, contract(origin_fix=anchor), active=DOCK))
    pid, throttle = arrived.proposal_id, arrived.command.throttle
    capped = max(throttle, -0.3429)

    def application(metadata, *, value=throttle, applied=True, mode="autonomy"):
        return (ControlApplication("d5", mode, applied, "applied",
                                   AutonomyControl(steering=0.0, throttle=value, metadata=metadata)),)

    selected = {"plugin_ids": ["homing"], "proposal_ids": [pid], "proposal_id": pid, "plugin_id": "homing"}
    variants = {
        "direct": application(selected),
        "composed_cap": application({"plugin_ids": ["homing"], "proposal_ids": [pid]}, value=capped),
        "veto": application(selected, applied=False),
        "displaced_plugin": application({"plugin_ids": ["recovery"], "proposal_ids": ["recovery:d5"],
                                         "proposal_id": "recovery:d5", "plugin_id": "recovery"}),
        "displaced_shared": application({"plugin_ids": ["homing", "recovery"], "proposal_ids": [pid, "recovery:d5"]}),
        "stale": application({**selected, "proposal_ids": ["homing:d4"], "proposal_id": "homing:d4"}),
        "missing_identity": application({}),
        "manual": application(selected, mode="manual"),
        "wrong_sign": application(selected, value=-throttle),
    }
    if variant == "consumed":
        shared[CONTROL_APPLICATIONS_KEY] = variants["direct"]
        plugin.propose(context(shared, 6, contract(origin_fix=anchor), active=DOCK))
        before = (shared[DOCK_KEY], shared[REACQUIRE_KEY])
        plugin.propose(context(shared, 7, contract(origin_fix=anchor), active=DOCK))  # no new application
        assert (shared[DOCK_KEY], shared[REACQUIRE_KEY]) == before
        return shared[LEDGER_KEY].credit, arrived.command.throttle, shared[DOCK_KEY], shared[REACQUIRE_KEY]
    shared[CONTROL_APPLICATIONS_KEY] = variants[variant]
    plugin.propose(context(shared, 6, contract(origin_fix=anchor), active=DOCK))
    return shared[LEDGER_KEY].credit, arrived.command.throttle, shared[DOCK_KEY], shared[REACQUIRE_KEY]


CREDIT_VARIANTS = {  # variant: (outcome, staged approach confirmed)
    "direct": ("credited", True), "composed_cap": ("credited", True), "veto": ("vetoed", False),
    "displaced_plugin": ("displaced", False), "displaced_shared": ("displaced", False), "stale": ("stale", False),
    "consumed": ("consumed", True), "missing_identity": ("unknown", False), "manual": ("manual", False),
    "wrong_sign": ("wrong_sign", False),
}


class ApplicationCreditTests(unittest.TestCase):
    """A staged dock proposal is confirmed once, and only by its own applied publication in its direction."""

    def test_each_reconciliation_outcome_confirms_or_keeps_the_last_state(self):
        for variant, (outcome, confirmed) in CREDIT_VARIANTS.items():
            with self.subTest(variant=variant):
                got, throttle, commit, episode = credit_transition(variant)
                self.assertLess(throttle, 0.0)
                self.assertEqual(got, outcome)  # "consumed": credited at tick 6, read again at tick 7
                if confirmed:
                    self.assertEqual((commit.direction, commit.tick), (-1, 5))
                    self.assertEqual((episode.stage, episode.approach), ("approach", -1))
                else:
                    self.assertEqual(commit, DockCommit(direction=1, tick=0))
                    self.assertEqual((episode.stage, episode.approach), ("returning", 0))

    def test_a_composed_cap_is_credited_through_its_sole_contribution(self):
        outcome, throttle, commit, _ = credit_transition("composed_cap")
        self.assertLess(throttle, -0.3429)  # the cap actually changed the executed command
        self.assertEqual((outcome, commit.direction), ("credited", -1))

    def test_an_exhaustion_is_never_deferred_by_credit(self):
        rows = LiveExhaustionTests()._visit([fix(0.3)] + LiveExhaustionTests._zigzag(10, step=0.1, turn=0.15))
        self.assertIn("no clear arc toward reacquisition exhausted", [row[3] for row in rows])
        self.assertEqual(rows[-1][2].phase, "recover")


class DockLedgerTests(unittest.TestCase):
    """The dock ledger records both fallback operands and reconciles the prior autonomy application."""

    @staticmethod
    def _application(throttle, *, plugin="homing", applied=True, mode="autonomy"):
        metadata = {} if plugin is None else {"plugin_ids": [plugin], "proposal_ids": ["p"], "proposal_id": "p",
                                              "plugin_id": plugin}
        return ControlApplication("d4", mode, applied, "applied",
                                  AutonomyControl(steering=0.0, throttle=throttle, metadata=metadata))

    def _ledger(self, applications=None, *, guard=None):
        shared = {REACQUIRE_KEY: Episode(anchor=fix(0.5, 0.2, 1.8)), DOCK_KEY: DockCommit(direction=1, tick=0),
                  STATE_KEY: PhaseState(phase="dock", dt_s=5.0 / 60.0, guard=guard),
                  PENDING_KEY: Pending("p", 4, 1, DockCommit(direction=1, tick=0))}
        if applications is not None:
            shared[CONTROL_APPLICATIONS_KEY] = tuple(applications)
        Homing().propose(context(shared, 5, contract(origin_fix=graph(0.6, 0.3, 2.0)), active=DOCK))
        return shared[LEDGER_KEY]

    def test_the_fallback_operands_and_live_box_are_recorded(self):
        ledger = self._ledger()
        self.assertEqual((ledger.tick, ledger.graph_only, ledger.leg_found, ledger.anchor_exhausted),
                         (5, True, False, False))
        self.assertEqual(ledger.reason, "return to last ray pose")
        self.assertFalse(ledger.in_box)
        self.assertAlmostEqual(ledger.distance, math.hypot(0.6, 0.3))
        self.assertEqual(ledger.as_trace()["distance"], round(math.hypot(0.6, 0.3), 4))

    def test_only_an_applied_homing_command_in_the_leg_direction_earns_credit(self):
        cases = ((self._application(0.3), True), (self._application(-0.3), False),
                 (self._application(0.3, plugin="recovery"), False), (self._application(0.3, plugin=None), False),
                 (self._application(0.3, applied=False), False), (self._application(0.3, mode="manual"), False))
        outcomes = ("credited", "wrong_sign", "displaced", "unknown", "vetoed", "manual")
        for (application, credited), outcome in zip(cases, outcomes, strict=True):
            with self.subTest(application=application):
                ledger = self._ledger([application])
                self.assertEqual((ledger.prior_credit, ledger.credit), (credited, outcome))
        self.assertEqual(self._ledger().prior_plugin, None)

    def test_a_filtered_cap_keeps_its_proposer_through_the_contribution_array(self):
        capped = ControlApplication("d4", "autonomy", True, "applied", AutonomyControl(
            steering=0.0, throttle=0.15, metadata={"plugin_ids": ["homing"], "proposal_ids": ["p"]}))
        ledger = self._ledger([capped])
        self.assertEqual((ledger.prior_plugin, ledger.prior_composed, ledger.prior_credit), ("homing", True, True))
        shared = ControlApplication("d4", "autonomy", True, "applied", AutonomyControl(
            steering=0.0, throttle=0.15, metadata={"plugin_ids": ["homing", "recovery"], "proposal_ids": ["p", "q"]}))
        self.assertEqual(self._ledger([shared]).prior_plugin, None)
