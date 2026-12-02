from math import pi
import unittest

from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import body_bearing, relative_pose, world_point
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


class TruthTests(unittest.TestCase):
    def test_place_zero_is_forward_left_in_action_seconds(self):
        origin = SimPose(0, 3, -4, pi / 2)
        pose = SimPose(1, 4, -2, pi / 4)
        forward, left, heading = relative_pose(origin, pose, 2)
        self.assertAlmostEqual(forward, 1)
        self.assertAlmostEqual(left, 0.5)
        self.assertAlmostEqual(heading, pi / 4)
        self.assertAlmostEqual(body_bearing(origin, 4, -4), pi / 2)
        wx, wz = world_point(origin, forward, left, 2)
        self.assertAlmostEqual(wx, pose.x)
        self.assertAlmostEqual(wz, pose.z)

    def test_left_command_has_positive_curvature_and_right_is_its_mirror(self):
        scene = trajectory_with_box().scene
        self.assertAlmostEqual(scene.curvature(-1), scene.full_speed / scene.turn_radius)
        self.assertAlmostEqual(scene.curvature(1), -scene.full_speed / scene.turn_radius)
        self.assertGreater(scene.curvature(-0.5), 0)
        self.assertLess(scene.curvature(-0.5), scene.curvature(-1) / 2)
