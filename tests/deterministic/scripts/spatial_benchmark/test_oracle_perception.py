from dataclasses import replace
from math import atan, atan2, cos, sin, tan
import unittest

import numpy as np

from autonomy.vehicle import FRONT_CAMERA_SENSOR_ID
from implementations.decision_cycle.perception.feeds.camera import CameraFrame
from scripts.spatial_benchmark.oracle_perception import OracleColumnPrior, OracleFeatureTracks, oracle_optics
from scripts.spatial_benchmark.simulator import SimPose
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


def camera_frame(stamp):
    return CameraFrame(FRONT_CAMERA_SENSOR_ID, stamp, np.zeros((3, 4, 3), np.uint8))


class OraclePerceptionTests(unittest.TestCase):
    def test_column_reports_quantized_wall_base_and_jambs(self):
        trajectory = trajectory_with_box()
        scene = trajectory.scene
        provider = OracleColumnPrior(trajectory, columns=33)
        prior = provider.infer(camera_frame(100), None)
        centre = prior.columns[16]
        focal = 240 / tan(scene.vertical_fov / 2)
        # Conservative rasterization includes the cell beginning at 1.40 m.
        raw_elevation = atan2(scene.camera_height, 1.4)
        expected_row = round(focal * tan(raw_elevation - scene.camera_pitch))
        self.assertEqual(centre.bearing, 0)
        self.assertAlmostEqual(centre.elevation, scene.camera_pitch + atan(expected_row / focal))
        self.assertAlmostEqual(centre.elevation_sigma, atan(1 / focal))
        self.assertGreater(centre.stop, 0)
        self.assertFalse(any(column.abstain for column in prior.columns))
        self.assertEqual(prior.optics_epoch, 0)
        self.assertAlmostEqual(prior.up[16], 0)
        self.assertAlmostEqual(prior.latitude[16], -scene.camera_pitch)
        for col, neighbour in zip(prior.columns[:-1], prior.columns[1:], strict=True):
            if (col.stop > 0) != (neighbour.stop > 0):
                self.assertGreater(col.jamb, 0.9)
                self.assertGreater(neighbour.jamb, 0.9)
        self.assertLess(centre.jamb, 0.1)
        optics = replace(oracle_optics(scene), epoch=9)
        self.assertEqual(provider.infer(camera_frame(200), optics).optics_epoch, 9)

    def test_open_floor_reports_negative_stop_at_range_limit(self):
        trajectory = trajectory_with_box()
        trajectory.scene = replace(trajectory.scene, boxes=())
        prior = OracleColumnPrior(trajectory, columns=3).infer(camera_frame(100), None)
        self.assertTrue(all(column.stop < 0 and column.jamb < 0.1 for column in prior.columns))
        expected = atan2(trajectory.scene.camera_height, 3 * trajectory.scene.full_speed)
        self.assertAlmostEqual(prior.columns[1].elevation, expected, delta=prior.columns[1].elevation_sigma)

    def test_floor_track_moves_as_predicted_by_the_pitched_camera(self):
        trajectory = trajectory_with_box()
        trajectory.scene = replace(trajectory.scene, boxes=())
        tracker = OracleFeatureTracks(trajectory, seed=4, floor_landmarks=1, noise_sigma=0.0)
        state, warm_up = tracker.update(None, camera_frame(100))
        self.assertIsNone(warm_up)
        trajectory.record(SimPose(1, 0.5, 0, 0), 1.0, 0.0)
        _, pair = tracker.update(state, camera_frame(200))
        track, = pair.tracks
        self.assertEqual(pair.image_size, (640, 480))
        self.assertEqual((pair.previous_captured_at_ms, pair.captured_at_ms), (100, 200))
        rng = np.random.default_rng(4)
        x, z = rng.uniform(-4, 4), rng.uniform(-3, 3)
        pitch, height = trajectory.scene.camera_pitch, trajectory.scene.camera_height
        focal = 240 / tan(trajectory.scene.vertical_fov / 2)
        for camera_x, pixels in ((0.0, track.previous), (0.5, track.current)):
            distance = x - camera_x
            depth = distance * cos(pitch) + height * sin(pitch)
            self.assertAlmostEqual(pixels[0], 319.5 + focal * z / depth)
            self.assertAlmostEqual(pixels[1], 239.5 + focal * (height * cos(pitch) - distance * sin(pitch)) / depth)
        self.assertEqual(track.min_eigenvalue, 1.0)

    def test_occlusion_depends_on_box_height_and_both_capture_poses(self):
        for height, visible in ((1.0, False), (0.02, True)):
            with self.subTest(height=height):
                trajectory = trajectory_with_box()
                box, = trajectory.scene.boxes
                trajectory.scene = replace(trajectory.scene, boxes=(replace(box, height=height),))
                tracker = OracleFeatureTracks(trajectory, seed=4, floor_landmarks=1, face_landmarks=0)
                # At the first pose the box is already behind the camera.
                trajectory.record(SimPose(1, 1.8, 0, 0), 1.0, 0.0)
                state, _ = tracker.update(None, camera_frame(100))
                trajectory.record(SimPose(2, 0, 0, 0), -1.0, 0.0)
                _, pair = tracker.update(state, camera_frame(200))
                self.assertEqual(bool(pair.tracks), visible)

    def test_division_lens_matches_the_native_corner(self):
        scene = replace(trajectory_with_box().scene, barrel_distortion=0.44)
        optics = oracle_optics(scene)
        corner = np.array((320, 240)) / optics.focal
        undistorted = corner * (1 + 2 * scene.barrel_distortion)
        distorted = undistorted / (1 + optics.distortion * (undistorted @ undistorted))
        np.testing.assert_allclose(distorted, corner)
