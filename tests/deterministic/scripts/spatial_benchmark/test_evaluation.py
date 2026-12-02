from dataclasses import replace
from math import pi
import unittest

from scripts.spatial_benchmark.evaluation import DecisionSample, spec_grade
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Trajectory
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


def surveyed_room():
    scene = replace(trajectory_with_box().scene, columns=2, rows=2, boxes=(), camera_height=0.01)
    origin = SimPose(0, 0, 0, 0)
    trajectory = Trajectory(scene, origin)
    samples = [DecisionSample(0, 0, origin, 0, 0, None, None, None, False)]
    for decision in range(1, 9):
        pose = SimPose(decision, 0, 0, (decision % 8) * pi / 4)
        trajectory.record(pose, 0, 0)
        samples.append(DecisionSample(decision, decision, pose, 0, 0, "explore", None, None, False))
    return trajectory, samples


def hold(trajectory, samples, *, phase="dock", throttle=0, excursion=None):
    origin = trajectory.origin
    if excursion is not None:
        trajectory.record(replace(excursion, frame=len(trajectory.frames)), 0, 0)
    pose = replace(origin, frame=len(trajectory.frames))
    trajectory.record(pose, 0, 0)
    samples.append(DecisionSample(len(samples), pose.frame, pose, throttle, 0, phase, None, None, False))


class SpecGradeTests(unittest.TestCase):
    def test_stationary_dock_passes_stop_and_stuck_is_a_separate_failure(self):
        trajectory, samples = surveyed_room()
        for _ in range(10):
            hold(trajectory, samples)
        grade = spec_grade(trajectory, samples, open_frontiers=0, budget=18)
        self.assertTrue(grade["passed"], grade)
        self.assertEqual(grade["stopped_decisions"], 10)
        samples[-1] = replace(samples[-1], phase="stuck_reported")
        grade = spec_grade(trajectory, samples, open_frontiers=0, budget=18)
        self.assertEqual(grade["failed_checks"], ["not_stuck"])

    def test_motion_between_equal_decision_poses_breaks_the_stop(self):
        for excursion in (SimPose(0, 0.01, 0, 0), SimPose(0, 0, 0, 0.01)):
            with self.subTest(excursion=excursion):
                trajectory, samples = surveyed_room()
                hold(trajectory, samples, phase="stop")
                hold(trajectory, samples, phase="stop", excursion=excursion)
                for _ in range(9):
                    hold(trajectory, samples, phase="stop")
                grade = spec_grade(trajectory, samples, open_frontiers=0, budget=19)
                self.assertEqual(grade["stopped_decisions"], 9)
                self.assertEqual(grade["failed_checks"], ["stopped"])

    def test_commanded_throttle_breaks_the_stop_even_if_body_does_not_move(self):
        trajectory, samples = surveyed_room()
        hold(trajectory, samples, phase="stop", throttle=0.15)
        for _ in range(9):
            hold(trajectory, samples, phase="stop")
        grade = spec_grade(trajectory, samples, open_frontiers=0, budget=18)
        self.assertEqual(grade["stopped_decisions"], 9)
