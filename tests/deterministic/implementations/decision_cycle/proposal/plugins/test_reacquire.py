"""Dock ray reacquisition: one return to the last ray pose, one different approach, then exhaustion."""

from dataclasses import replace
import unittest

from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.homing.plugin import (
    DOCK_KEY, REACQUIRE_KEY, DockCommit, Episode, Homing,
)
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, PhaseState, advance
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import commit_dwell_ticks
from implementations.decision_cycle.proposal.shared.traversal_strategy.graph_guard import GraphAnchor, Pose2
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import REACQUIRE
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Reacquisition
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, mission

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
        plugin.propose(context(shared, 5, contract(origin_fix=anchor), active=DOCK))
        self.assertEqual(shared[REACQUIRE_KEY].stage, "approach")
        self.assertEqual(shared[REACQUIRE_KEY].approach, -1)
        self.assertEqual(shared[DOCK_KEY].direction, -1)
        # The different approach ends when its direction is released without a ray or a capture.
        shared[DOCK_KEY] = DockCommit(direction=1, tick=6)
        exhausted = plugin.propose(context(shared, 9, contract(origin_fix=anchor), active=DOCK))
        self.assertIsNone(exhausted.command)
        self.assertEqual(REACQUIRE.read(shared), Reacquisition(9, "exhausted", 0))
        self.assertEqual(shared[REACQUIRE_KEY].stage, "spent")
        plugin.propose(context(shared, 10, contract(origin_fix=anchor), active=DOCK))
        self.assertEqual(REACQUIRE.read(shared).status, "idle")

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
        self.assertIsNotNone(shared[DOCK_KEY].leg)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "idle")

    def test_an_exhausted_anchor_yields_to_the_return_and_drops_the_displaced_leg(self):
        ray = Pose2(0.0, 0.0, 0.0)
        candidate, shared = self._propose(GraphAnchor(ray=ray, envelope0=None, k=32, length=0.594378,
                                                      turn=1.810895, previous=ray))
        self.assertIn("return to last ray pose", candidate.reason)
        self.assertEqual(shared[REACQUIRE_KEY].stage, "returning")
        self.assertEqual(shared[DOCK_KEY], DockCommit(tick=5))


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


if __name__ == "__main__":
    unittest.main()
