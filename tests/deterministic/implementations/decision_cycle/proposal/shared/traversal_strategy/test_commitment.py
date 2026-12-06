from dataclasses import replace
from math import pi
import unittest

from implementations.decision_cycle.proposal.shared.traversal_strategy.commitment import (
    COMMIT_TICKS,
    Subgoal,
    drive_committed,
    kept_subgoal,
)
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, fix

KEY = "test.subgoal"
LOOSE = {"tolerance": 0.1, "heading_tolerance": 0.35}


class CommitmentTests(unittest.TestCase):
    def test_a_subgoal_is_kept_for_its_objective_until_reached_or_held_long_enough(self):
        memory = {KEY: Subgoal("edge", (0.5, 0.0), None, "approach", since=1)}
        self.assertEqual(kept_subgoal(memory, KEY, "edge", contract(frame_index=2), **LOOSE).label, "approach")
        self.assertIsNone(kept_subgoal(memory, KEY, "other", contract(frame_index=2), **LOOSE))
        self.assertIsNone(kept_subgoal(memory, KEY, "edge", contract(frame_index=1 + COMMIT_TICKS), **LOOSE))
        self.assertIsNone(kept_subgoal(memory, KEY, "edge", contract(frame_index=2, origin_fix=fix(0.45)), **LOOSE))
        self.assertIsNone(kept_subgoal(None, KEY, "edge", contract(frame_index=2), **LOOSE))

    def test_a_subgoal_with_a_heading_is_reached_only_facing_it(self):
        memory = {KEY: Subgoal("edge", (0.5, 0.0), pi / 2, "view", since=1)}
        there = contract(frame_index=2, origin_fix=fix(0.5))
        self.assertIsNotNone(kept_subgoal(memory, KEY, "edge", there, **LOOSE))
        facing = replace(there, origin_fix=fix(0.5, heading=pi / 2 - 0.3))
        self.assertIsNone(kept_subgoal(memory, KEY, "edge", facing, **LOOSE))

    def test_drive_committed_chooses_afresh_only_when_the_kept_subgoal_is_spent_or_has_no_arc(self):
        seam = contract(frame_index=5)
        memory = {KEY: Subgoal("edge", (0.5, 0.0), None, "approach", since=1)}
        fresh = ((0.3, 0.2), pi / 2, "view")
        driven = drive_committed(memory, KEY, "edge", seam, choose=lambda: fresh, drive=lambda goal: goal.label, **LOOSE)
        self.assertEqual(driven, "approach")
        self.assertEqual(memory[KEY].since, 1)

        def no_arc_to_the_kept(goal: Subgoal) -> str | None:
            return None if goal.label == "approach" else goal.label

        driven = drive_committed(memory, KEY, "edge", seam, choose=lambda: fresh, drive=no_arc_to_the_kept, **LOOSE)
        self.assertEqual(driven, "view")
        self.assertEqual(memory[KEY], Subgoal("edge", (0.3, 0.2), pi / 2, "view", since=5))
