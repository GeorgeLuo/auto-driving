"""Exercise geometric estimation with synthetic bearings and timestamped controls."""

from dataclasses import replace
import math
import unittest

import numpy as np

from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import KeyframeTopometricSlam
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import (
    Pose, TrackBearings, bearings_from_tracks, integrate, rotation,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import FLAT, PRIOR, VERIFIED, arbitrate
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    Keyframe, Scan, encode_columns, floor_columns, project,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.registration import Contour, register
from implementations.decision_cycle.memory.shared.spatial_contract.values import Kinematics, Progress, RiskBudget
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid, GridView
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import (
    MapHistory, MapPipeline, MapPose, RayMap,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.values import Calibration, Contacts
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior, ColumnPrior, FeatureTrack, FeatureTracks, Optics,
)

OPTICS = Optics(300, 0.06, 0.2, -0.17, (0.0,) * 16, 3, height=0.2, height_sigma=0.001)
KINEMATICS = Kinematics(2, 0.5, 2, 2, 0, 0.1, 1, 0.5, (2.0, 0.0, -2.0))
IMAGE_SIZE = (640, 480)


def pixels(ray, optics):
    x, left, up = ray
    depth = x * math.cos(optics.pitch) - up * math.sin(optics.pitch)
    down = -x * math.sin(optics.pitch) - up * math.cos(optics.pitch)
    ideal = rotation(-optics.roll) @ np.array((-left, down)) / depth
    return tuple((np.array(IMAGE_SIZE) - 1) / 2 + optics.focal * ideal / (1 + optics.distortion * (ideal @ ideal)))


def application(time, throttle, steering=0.0):
    return ControlApplication(None, "autonomy", True, "applied",
                              AutonomyControl(throttle=throttle, steering=steering), delivered_at_ms=time)


def corner_prior(pose, optics):
    """Cast a synthetic bearing fan at a three-sided, asymmetric room."""
    columns = []
    for bearing in np.linspace(-0.95, 0.95, 65):
        direction = bearing + pose.heading
        dz = math.sin(direction)
        side = ((0.40 if dz > 0 else -0.36) - pose.z) / dz if abs(dz) > 1e-8 else math.inf
        distance = min(side, (0.85 - pose.x) / math.cos(direction))
        columns.append(ColumnPrior(bearing, math.atan2(optics.height, distance), 0.001, 8, 0, False))
    return BoundaryPrior(tuple(columns), (), (), optics.epoch)


class KeyframeTests(unittest.TestCase):
    def test_round_trip_levels_pitch_roll_and_division_distortion(self):
        before = np.array((0.8, -0.2, 0.14))
        after = np.array((1.0, 0.26, -0.31))
        tracks = FeatureTracks(100, 0, (FeatureTrack(pixels(before, OPTICS), pixels(after, OPTICS), 1),),
                               image_size=IMAGE_SIZE)
        rays = bearings_from_tracks(tracks, OPTICS)
        np.testing.assert_allclose(rays.previous[0], before / np.linalg.norm(before[:2]), atol=1e-12)
        np.testing.assert_allclose(rays.current[0], after / np.linalg.norm(after[:2]), atol=1e-12)
        self.assertIsNone(bearings_from_tracks(replace(tracks, image_size=None), OPTICS))

    def test_odometry_uses_gain_curve_lag_and_delayed_writes(self):
        idle, left, reverse = application(-200, 0), application(100, 0.5, -1), application(600, -1)
        first = integrate(Pose(), 0, 150, KINEMATICS, applications=(idle, left), command=None)
        self.assertEqual(first.pose, Pose())
        second = integrate(first.pose, 150, 1000, KINEMATICS, applications=(left, reverse), command=first.command,
                           pending=first.pending)
        expected = (math.sin(1) / 2 - 0.15 * math.cos(1), (1 - math.cos(1)) / 2 - 0.15 * math.sin(1), 1.0)
        np.testing.assert_allclose((second.pose.x, second.pose.z, second.pose.heading), expected, atol=1e-12)
        clamped = integrate(first.pose, 150, 1000, KINEMATICS, applications=(left, reverse), command=first.command,
                            pending=first.pending, clamped=True)
        self.assertEqual(clamped.pose, first.pose)
        self.assertEqual(clamped.path, ())
        self.assertGreater(clamped.variance[0], second.variance[0])

    def test_robust_registration_recovers_an_se2_offset(self):
        x = np.linspace(0, 0.8, 17)
        points = np.vstack((np.column_stack((x, np.zeros_like(x))), np.column_stack((0.8 * np.ones(16), x[1:]))))
        target = Contour(points, np.full(len(points), 0.01), np.ones(len(points) - 1, dtype=bool))
        expected = Pose(0.046, -0.034, 0.065)
        local = (points - (expected.x, expected.z)) @ rotation(expected.heading)
        source = np.vstack((local, ((8, 10), (0.3, 0.13))))
        scan = Contour(source, np.full(len(source), 0.01), np.zeros(len(source) - 1, dtype=bool))
        fit = register(scan, target, Pose())
        self.assertTrue(fit.valid)
        np.testing.assert_allclose((fit.pose.x, fit.pose.z, fit.pose.heading),
                                   (expected.x, expected.z, expected.heading), atol=0.001)
        self.assertTrue((np.diag(fit.covariance) > 0).all())
        wall = Contour(points[:17], target.sigma[:17], target.connected[:16])
        self.assertFalse(register(wall, wall, Pose()).valid)

    def test_sprt_requires_observable_motion_and_distinguishes_structure_from_floor(self):
        motion = Pose(0.20, 0.055, 0.12)
        angles = np.array((-0.019, -0.009, 0.0, 0.008, 0.019))
        direction = np.column_stack((np.cos(angles), np.sin(angles)))
        for elevation, expected in ((0.32, VERIFIED), (0.0, FLAT)):
            with self.subTest(elevation=elevation):
                current = np.column_stack((0.9 * direction, np.full(len(angles), elevation - OPTICS.height)))
                previous = np.column_stack((motion.points(current[:, :2]), current[:, 2]))
                tracks = TrackBearings(previous / np.linalg.norm(previous[:, :2], axis=1)[:, None],
                                       current / np.linalg.norm(current[:, :2], axis=1)[:, None], np.ones(len(angles)))
                args = (np.array([0.0]), np.array([0.9]), np.array([0.01]), np.array([True]))
                _, stationary, _ = arbitrate(*args, pose=Pose(), previous=Pose(), height=OPTICS.height,
                                             tracks=tracks, evidence=None)
                self.assertEqual(stationary[0], PRIOR)
                _, labels, _ = arbitrate(*args, pose=motion, previous=Pose(), height=OPTICS.height,
                                         tracks=tracks, evidence=None)
                self.assertEqual(labels[0], expected)

    def test_place_ray_projection_moves_boundary_and_respects_the_blind_band(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior(tuple(ColumnPrior(a, math.atan2(OPTICS.height, 0.75), 0.002, 5, 0, False)
                                       for a in (-0.08, 0.0, 0.08)), (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3.0, image_size=IMAGE_SIZE)
        rays = encode_columns(columns, np.array([PRIOR, PRIOR, VERIFIED]), columns.ranges)
        place = Keyframe("place-0", Pose(), (0,) * 9, (Scan(Pose(), 1, rays, columns.epoch, columns.height),))
        before = project(grid, (place,), height=OPTICS.height, radius=0.05)
        self.assertTrue(np.isfinite(before.prior_sigma[grid.cell(0.75, 0.0)]))
        self.assertTrue(before.free[grid.cell(0.5, 0.0)])
        self.assertFalse(before.free[grid.cell(0.02, 0.0)])
        moved = replace(place, pose=Pose(0.125, 0.125, math.pi / 2))
        after = project(grid, (moved,), height=OPTICS.height, radius=0.05)
        self.assertTrue(np.isfinite(after.prior_sigma[grid.cell(0.125, 0.875)]))
        self.assertFalse(np.isfinite(after.prior_sigma[grid.cell(0.75, 0.0)]))

    def test_origin_fix_matches_place_zero_and_reports_freshness(self):
        calib = Calibration(OPTICS, KINEMATICS, False, (), ())
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        slam = KeyframeTopometricSlam(footprint_radius=0.1)
        initial = UnderstandingInputs(1, 0, corner_prior(Pose(), OPTICS), None, None, None, None)
        state, estimate = slam.update(None, initial, calibration=calib, contacts=contacts, clearance=None)
        self.assertFalse(estimate.origin_fix.valid)
        expected = Pose(0.04, 0.018, 0.055)
        # Supply a nearby geometric view and an intentionally incomplete control interval.
        step = replace(initial, frame_index=2, timestamp_ms=100, boundary=corner_prior(expected, OPTICS))
        state, estimate = slam.update(state, step, calibration=calib, contacts=contacts, clearance=None)
        fix = estimate.origin_fix
        self.assertTrue(fix.valid)
        self.assertEqual((fix.source, fix.age), ("ray_registration", 0))
        np.testing.assert_allclose((fix.x, fix.z, fix.heading), (expected.x, expected.z, expected.heading), atol=0.008)
        lost = replace(step, frame_index=3, timestamp_ms=200, boundary=None)
        _, estimate = slam.update(state, lost, calibration=calib, contacts=contacts, clearance=None)
        self.assertFalse(estimate.origin_fix.valid)
        self.assertEqual(estimate.origin_fix.age, 1)

    def test_ray_envelope_carries_prior_uncertainty_and_abstains_at_range_cap(self):
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.06, turn_radius=0.3)
        occupied = np.zeros(grid.shape, bool)
        prior = np.full(grid.shape, np.nan)
        hit = grid.cell(0.8, 0)
        prior[hit] = 0.037
        rays = RayMap(np.ones(grid.shape, bool), occupied, prior, occupied,
                      {"place-0": pose}, {}, "place-0", "place-0")
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, rays)
        front = estimate.envelope.bearings.index(0.0)
        self.assertEqual(estimate.envelope.provenance[front], "prior_only")
        self.assertAlmostEqual(estimate.envelope.sigma[front], 0.037)
        self.assertEqual(estimate.envelope.provenance[0], "abstain")
        self.assertEqual(estimate.envelope.tau[0], 1.5)

        occupied[hit] = True
        no_prior = np.full(grid.shape, np.nan)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, prior_sigma=no_prior))
        self.assertEqual(estimate.envelope.provenance[front], "parallax_verified")
