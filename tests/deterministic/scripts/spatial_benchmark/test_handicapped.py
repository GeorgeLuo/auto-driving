"""Exercise calibration, multi-view evidence and registration through the benchmark provider."""

from dataclasses import replace
from math import atan, pi
import unittest

import numpy as np

from scripts.spatial_benchmark.handicapped import CameraPhysics, HandicappedOracleSlam
from scripts.spatial_benchmark.oracle import OracleCalibration, OracleSlam
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import TruthFrame
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box
from tests.deterministic.scripts.spatial_benchmark.test_oracle import inputs


class HandicappedTests(unittest.TestCase):
    def setUp(self):
        self.trajectory = trajectory_with_box()
        self.calibration = OracleCalibration(self.trajectory).calibration

    def update(self, slam, state=None, tick=1):
        return slam.update(state, inputs(tick), calibration=self.calibration, contacts=None, clearance=None)

    def pose(self, x=0.0, z=0.0, heading=0.0):
        frame = len(self.trajectory.frames)
        self.trajectory.frames.append(TruthFrame(SimPose(frame, x, z, heading), 0, 0, False))

    def test_no_handicaps_is_the_reference_provider(self):
        oracle = OracleSlam(self.trajectory)
        handicapped = HandicappedOracleSlam(self.trajectory, handicaps=frozenset())
        _, reference = self.update(oracle)
        _, actual = self.update(handicapped)
        self.assertEqual(actual, reference)

    def test_range_only_preserves_geometry_and_uses_best_view_sigma(self):
        oracle = OracleSlam(self.trajectory)
        handicapped = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"range"}))
        a, _ = self.update(oracle)
        b, _ = self.update(handicapped)
        for frame in range(1, 7):
            self.pose(0.1 * frame)
        a, reference = self.update(oracle, a, 2)
        b, actual = self.update(handicapped, b, 2)
        forward = actual.envelope.bearings.index(0.0)
        self.assertEqual(actual.graph, reference.graph)
        self.assertEqual(replace(actual.envelope, sigma=reference.envelope.sigma), reference.envelope)
        wall = handicapped.grid.cell(1.45, 0.025)
        x, z = handicapped.grid.centre(*wall)
        r = np.hypot(x - 0.6, z) / self.trajectory.scene.full_speed
        h, focal = self.calibration.camera_height_tau, self.calibration.optics.focal
        self.assertAlmostEqual(b.wall_sigma[wall], atan(1 / focal) * (h * h + r * r) / h)
        self.assertAlmostEqual(actual.envelope.sigma[forward], b.wall_sigma[wall], places=5)
        self.pose(heading=pi)
        c, _ = self.update(handicapped, b, 3)
        self.assertEqual(c.wall_sigma[wall], b.wall_sigma[wall])

    def test_parallax_requires_translation_and_retains_old_views(self):
        slam = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"parallax"}))
        state, _ = self.update(slam)
        cell = slam.grid.cell(0.9, 0)
        self.assertFalse(state.verified[cell])
        self.pose(heading=0.1)
        rotated, _ = self.update(slam, state, 2)
        self.assertFalse(rotated.verified[cell])
        self.pose(heading=pi)
        hidden, _ = self.update(slam, rotated, 3)
        self.pose(x=0.2, z=0.18)
        translated, _ = self.update(slam, hidden, 4)
        self.assertTrue(translated.verified[cell])
        self.assertFalse(state.verified[cell])

    def test_braking_scope_keeps_clearance_but_excludes_distant_provisional_floor(self):
        ray = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"parallax"}))
        braking = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"parallax"}), zp_scope="braking")
        a, _ = self.update(ray)
        b, _ = self.update(braking)
        for frame in range(1, 7):
            self.pose(0.1 * frame)
        _, wide = self.update(ray, a, 2)
        _, local = self.update(braking, b, 2)
        self.assertEqual(replace(wide.envelope, zero_parallax=local.envelope.zero_parallax), local.envelope)
        self.assertGreaterEqual(sum(wide.envelope.zero_parallax), sum(local.envelope.zero_parallax))

    def test_registration_needs_a_prior_overlapping_nonparallel_surface(self):
        box = self.trajectory.scene.boxes[0]
        flanking = replace(box, x=1.1, z=0.55, width=0.75, depth=0.1)
        self.trajectory.scene = replace(self.trajectory.scene, boxes=(box, flanking))
        slam = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"registration"}))
        state, first = self.update(slam)
        self.assertEqual((first.origin_fix.source, first.origin_fix.age), ("graph", 1))
        state, repeated = self.update(slam, state, 2)
        self.assertEqual((repeated.origin_fix.source, repeated.origin_fix.age), ("ray_registration", 0))
        self.pose(heading=pi)
        _, back = self.update(slam, state, 3)
        self.assertEqual((back.origin_fix.source, back.origin_fix.age), ("graph", 1))
        self.assertAlmostEqual(abs(back.origin_fix.heading), pi)
        self.assertEqual(back.origin_fix.covariance, (0.0,) * 9)
        self.assertFalse(back.aperture_limited)

    def test_single_face_cannot_register(self):
        slam = HandicappedOracleSlam(self.trajectory, handicaps=frozenset({"registration"}))
        state, _ = self.update(slam)
        _, second = self.update(slam, state, 2)
        self.assertEqual(second.origin_fix.source, "graph")

    def test_exact_parallax_accepts_lateral_baseline_and_decays_with_range(self):
        physics = CameraPhysics(0.04, 400.0, 0.0025, 0.015)
        near, far = physics.parallax_px(
            np.array([[1.0, 0.0], [2.0, 0.0]]), np.zeros(2), np.array([0.0, 0.0]), np.array([0.0, 0.1]),
        )
        self.assertGreater(near, far)
        self.assertGreater(far, 0.0)
