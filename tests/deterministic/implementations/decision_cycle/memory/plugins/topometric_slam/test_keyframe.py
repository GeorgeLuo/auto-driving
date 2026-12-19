"""Exercise geometric estimation with synthetic bearings and timestamped controls."""

from dataclasses import replace
import math
import unittest
from unittest.mock import patch

import numpy as np

from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import (
    DOCK_BOX, ORIGIN_FIX_CARRY, ORIGIN_MIN_INFORMATION, SLACK_RETURN, KeyframeTopometricSlam, _first_reference,
    _initial_state, _reference,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import (
    Odometry, Pose, TrackBearings, bearings_from_tracks, integrate, rotation,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import A, B, W_min, FLAT, PRIOR, VERIFIED, Samples, arbitrate
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    CAPPED, RAY, Fusion, Keyframe, Scan, encode_columns, encode_floor, endpoints, floor_columns, project, project_incremental,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.registration import (
    MIN_INFORMATION, Contour, Registration, register,
)
from implementations.decision_cycle.memory.shared.spatial_contract.values import Kinematics, Progress, RiskBudget
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import frontiers as frontiers_module
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import GAIN_RANGE
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import (
    FREE,
    UNKNOWN,
    FloorGrid,
    GridView,
    visible_floor_trace,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import (
    MapHistory, MapPipeline, MapPose, RayMap,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.values import Calibration, Contacts
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import FIX_MAX_AGE, dock_fix
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior, ColumnPrior, FeatureTrack, FeatureTracks, Optics,
)

OPTICS = Optics(300, 0.06, 0.2, -0.17, (0.0,) * 16, 3)
HEIGHT = 0.2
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


def corner_prior(pose):
    """Cast a synthetic bearing fan at a three-sided, asymmetric room."""
    columns = []
    for bearing in np.linspace(-0.95, 0.95, 65):
        direction = bearing + pose.heading
        dz = math.sin(direction)
        side = ((0.40 if dz > 0 else -0.36) - pose.z) / dz if abs(dz) > 1e-8 else math.inf
        distance = min(side, (0.85 - pose.x) / math.cos(direction))
        columns.append(ColumnPrior(bearing, math.atan2(HEIGHT, distance), 0.001, 8, 0, False))
    return BoundaryPrior(tuple(columns), (), (), OPTICS.epoch)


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
                current = np.column_stack((0.9 * direction, np.full(len(angles), elevation - HEIGHT)))
                previous = np.column_stack((motion.points(current[:, :2]), current[:, 2]))
                tracks = TrackBearings(previous / np.linalg.norm(previous[:, :2], axis=1)[:, None],
                                       current / np.linalg.norm(current[:, :2], axis=1)[:, None], np.ones(len(angles)))
                args = (np.array([0.0]), np.array([0.9]), np.array([0.01]), np.array([True]))
                for baseline, sample in ((Pose(), tracks), (motion, replace(tracks, texture=np.zeros(len(angles)))),
                                         (motion, None)):
                    silent = arbitrate(*args, pose=motion, motion=baseline, height=HEIGHT, tracks=sample, evidence=None)
                    self.assertEqual(silent.labels[0], PRIOR)
                    self.assertEqual(silent.boundary.odds[0], 0)
                    self.assertEqual(silent.boundary.weight[0], 0)
                    self.assertFalse(silent.floor.weight.any())
                observed = arbitrate(*args, pose=motion, motion=motion, height=HEIGHT, tracks=tracks, evidence=None)
                self.assertEqual(observed.labels[0], expected)
                self.assertGreater(observed.boundary.weight[0], W_min)

    def test_place_ray_projection_moves_boundary_and_respects_the_blind_band(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior(tuple(ColumnPrior(a, math.atan2(HEIGHT, 0.75), 0.002, 5, 0, False)
                                       for a in (-0.08, 0.0, 0.08)), (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3.0, height=HEIGHT, image_size=IMAGE_SIZE)
        rays = encode_columns(columns, np.array([PRIOR, PRIOR, VERIFIED]), Samples(np.array([0.0, 0.0, A + 1]), np.array([0.0, 0.0, 1.0])))
        place = Keyframe("place-0", Pose(), (0,) * 9, (Scan(Pose(), 1, rays, columns.epoch, OPTICS),))
        before = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        self.assertTrue(np.isfinite(before.prior_sigma[grid.cell(0.749, 0.0)]))
        self.assertFalse(before.free[grid.cell(0.5, 0.0)])
        self.assertFalse(before.free[grid.cell(0.02, 0.0)])
        moved = replace(place, pose=Pose(0.125, 0.125, math.pi / 2))
        after = project(grid, (moved,), height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        self.assertTrue(np.isfinite(after.prior_sigma[grid.cell(0.125, 0.874)]))
        self.assertFalse(np.isfinite(after.prior_sigma[grid.cell(0.75, 0.0)]))

    def test_raw_rays_reproject_on_optics_epoch_change(self):
        boundary = corner_prior(Pose())
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.zeros(len(columns.ranges))), columns.epoch, OPTICS)
        before = endpoints(scan, HEIGHT, OPTICS, far=3)
        shifted = replace(OPTICS, pitch=OPTICS.pitch + 0.07, epoch=OPTICS.epoch + 1)
        after = endpoints(scan, HEIGHT, shifted, far=3)
        i = len(before.points) // 2
        self.assertLess(np.linalg.norm(after.points[i]), np.linalg.norm(before.points[i]))
        scaled = endpoints(scan, 2 * HEIGHT, OPTICS, far=3)
        np.testing.assert_allclose(scaled.points, 2 * before.points)

    def test_stop_beyond_cap_keeps_the_uncertain_tail_unseen(self):
        boundary = BoundaryPrior((ColumnPrior(0, math.atan2(HEIGHT, 3.05), 0.002, 8, 0, False),), (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        self.assertTrue(columns.over_cap[0])
        self.assertFalse(columns.stops[0])
        self.assertLess(columns.ranges[0], 3)
        scan = Scan(Pose(), 1, encode_columns(columns, np.array([VERIFIED])), columns.epoch, OPTICS)
        self.assertEqual(np.frombuffer(scan.rays, dtype=RAY)["kind"][0], CAPPED)
        self.assertEqual(len(endpoints(scan, HEIGHT, OPTICS, far=3).points), 0)
        ray = np.array([[1.0, 0.0, -HEIGHT / 2.96]])
        samples = Samples(np.array([-2.0]), np.array([1.0]))
        tracks = TrackBearings(ray, ray, np.ones(1))
        self.assertEqual(encode_floor(columns, tracks, samples, far=3, scale=1, resolution=0.025), b"")

    def test_cold_start_uses_footprint_without_certifying_blind_band(self):
        calibration = Calibration(OPTICS, KINEMATICS, False, (), (), camera_height_tau=HEIGHT)
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        provider = KeyframeTopometricSlam(footprint_radius=0.1)
        state, estimate = provider.update(None, UnderstandingInputs(1, 0, None, None, None, None, None),
                                          calibration=calibration, contacts=contacts, clearance=None)
        front = estimate.envelope.bearings.index(0.0)
        self.assertEqual(estimate.envelope.provenance[front], "abstain")
        self.assertLess(estimate.envelope.tau[front], 0.06)
        self.assertTrue(estimate.needs)
        projected = provider._project(state)
        self.assertTrue(projected.traversed_centres.any())
        self.assertFalse(projected.free.any())

    def test_fusion_needs_observability_and_does_not_erase_verified_contact(self):
        fusion = Fusion.empty((1, 4))
        fusion.prior[0, :2] = 2
        fusion.sigma[0, :2] = 0.04
        fusion.parallax[0, 1] = 2 * B
        fusion.weight[0, 1] = W_min
        fusion.traversed[0, 2:] = True
        fusion.contact[0, 3] = 1
        observations = fusion.observations()
        self.assertTrue(observations.zero_parallax[0, 0])
        self.assertAlmostEqual(observations.prior_sigma[0, 0], 0.04)
        self.assertFalse(observations.free.any())
        self.assertTrue(observations.footprint[0, 2])
        self.assertTrue(observations.verified[0, 3])
        self.assertFalse(observations.footprint[0, 3])
        fusion.weight[0, 1] += 1
        self.assertTrue(fusion.observations().free[0, 1])

    def test_fusion_ignores_weak_high_sigma_prior_splatter(self):
        fusion = Fusion.empty((1, 2))
        fusion.prior[0] = (0.1, 2.0)
        fusion.sigma[0] = (0.4, 0.04)
        observations = fusion.observations()
        self.assertTrue(np.isnan(observations.prior_sigma[0, 0]))
        self.assertTrue(np.isfinite(observations.prior_sigma[0, 1]))

    def test_valid_registration_bounds_covariance_to_anchor(self):
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        state = _initial_state(inputs)
        anchor = state.places[0]
        measurement = np.diag([0.001, 0.002, 0.003])
        odometry = Odometry(Pose(), (0.01, 0.02, 0.03), (), None, ())
        module = KeyframeTopometricSlam.__module__
        with patch(f"{module}._reference", return_value=object()), patch(f"{module}.register") as register_fit:
            for tick in range(20):
                scan = Scan(Pose(), tick)
                register_fit.return_value = Registration(Pose(0.002 * tick, 0, 0), measurement, 1.0, True)
                result = KeyframeTopometricSlam._register(state, odometry, scan, anchor, height=HEIGHT, optics=OPTICS)
                state = replace(state, pose=result.pose, covariance=result.covariance)
                np.testing.assert_allclose(state.covariance, measurement)
            register_fit.return_value = replace(register_fit.return_value, valid=False)
            result = KeyframeTopometricSlam._register(state, odometry, scan, anchor, height=HEIGHT, optics=OPTICS)
            self.assertTrue(np.all(result.covariance.diagonal() > measurement.diagonal()))

    def test_invalid_registration_keeps_odometry_prediction(self):
        state = _initial_state(UnderstandingInputs(1, 0, None, None, None, None, None))
        expected = Pose(0.08, 0.03, -0.12)
        odometry = Odometry(expected, (0.01, 0.02, 0.03), (), None, ())
        module = KeyframeTopometricSlam.__module__
        invalid = Registration(Pose(0.5, 0.4, 0.3), np.eye(3), 0.5, False)
        with patch(f"{module}._reference", return_value=object()), patch(f"{module}.register", return_value=invalid):
            result = KeyframeTopometricSlam._register(
                state, odometry, Scan(Pose(), 1), state.places[0], height=HEIGHT, optics=OPTICS,
            )
        self.assertEqual(result.pose, expected)

    def test_imaged_floor_has_no_inter_ray_checkerboard_holes_at_range(self):
        grid = FloorGrid(8, 8, 0.025)
        boundary = BoundaryPrior(
            tuple(ColumnPrior(math.radians(a), math.atan2(HEIGHT, 2.5), 0.001, -8, 0, False)
                  for a in (-0.75, 0.75)), (), (), OPTICS.epoch,
        )
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.full(2, PRIOR)), optics=OPTICS, image_size=IMAGE_SIZE)
        evidence = project(grid, (Keyframe("place-0", Pose(), (0,) * 9, (scan,)),),
                           height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        x, z = grid.centres()
        between = (abs(x - 2) < 0.025) & (abs(np.arctan2(z, x)) < math.radians(0.75))
        self.assertTrue(between.any())
        self.assertTrue(evidence.prior_free[between].all())

    def test_unknown_limited_bearing_stays_abstain_even_after_crossing_prior_free(self):
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.05, turn_radius=0.3)
        x, z = grid.centres()
        prior_free = (x < 0.15) & (x > -0.2) & (abs(z) < 0.4)
        empty = np.zeros(grid.shape, bool)
        rays = RayMap(empty, empty, np.full(grid.shape, np.nan), empty,
                      {"place-0": pose}, {}, "place-0", "place-0", prior_free=prior_free)
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, rays)
        forward = estimate.envelope.bearings.index(0.0)
        self.assertTrue(estimate.envelope.zero_parallax[forward])
        self.assertEqual(estimate.envelope.provenance[forward], "abstain")
        self.assertTrue(any(need.bearing == 0.0 for need in estimate.needs))

    def test_distant_noisy_stop_parallax_is_variance_weighted(self):
        grid = FloorGrid(8, 8, 0.025)
        for distance, expected in ((0.5, True), (2.5, False)):
            with self.subTest(distance=distance):
                scan = self._floor_scan(distance, 0.008, odds=2 * A)
                place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
                observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
                self.assertEqual(observed.verified.any(), expected)

    def test_imaged_floor_extends_beyond_endpoint_weight_cutoff(self):
        grid = FloorGrid(8, 8, 0.025)
        scan = self._floor_scan(2.8, 0.004, prior=-8)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertTrue(observed.prior_free[grid.cell(2.5, 0)])
        self.assertFalse(observed.prior_free[grid.cell(2.85, 0)])
        self.assertFalse(observed.prior_free[grid.cell(0.02, 0)])

    def test_wall_moat_suppresses_phantom_wall_frontiers_without_marking_free(self):
        grid = FloorGrid(4, 4, 0.025)
        scan = self._floor_scan(1.2, 0.006, odds=A)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        cell = grid.cell(1.14, 0)
        self.assertTrue(observed.wall_moat[cell])
        self.assertFalse(observed.prior_free[cell] or observed.free[cell])

        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.05, turn_radius=0.3)
        raster = np.full(grid.shape, FREE, np.int8)
        moat = np.zeros(grid.shape, bool)
        moat[grid.cell(1.125, 0)[0], :] = True
        raster[moat] = UNKNOWN
        empty = np.zeros(grid.shape, bool)
        rays = RayMap(raster == FREE, empty, np.full(grid.shape, np.nan), empty,
                      {"place-0": pose}, {}, "place-0", "place-0", wall_moat=moat)
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, with_moat = mapper.update_rays(MapHistory(), pose, inputs, rays)
        _, without_moat = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, wall_moat=None))
        self.assertFalse(with_moat.graph.frontiers)
        self.assertTrue(without_moat.graph.frontiers)
        self.assertEqual(with_moat.envelope, without_moat.envelope)

    def test_near_wall_face_stops_gain_rays_even_when_too_uncertain_for_the_prior(self):
        # RR2 (carbon-3-response.md:163): a departure within the gain range is recorded as a gain stop, though
        # its range uncertainty keeps it out of the prior, the verified walls and the wall moat. The stop sits at
        # the departure's far bound (range plus two deviations); the ambiguous band before it stays gainable.
        # Expected geometry is the constructed column: a departure at ``distance`` ahead with range deviation sigma.
        grid = FloorGrid(8, 8, 0.025)
        for distance, kind, stop_range, expected in (
            (1.2, PRIOR, GAIN_RANGE, True), (1.2, PRIOR, 0.0, False), (1.2, FLAT, GAIN_RANGE, False),
            (1.6, PRIOR, GAIN_RANGE, False),
        ):
            with self.subTest(distance=distance, kind=kind, stop_range=stop_range):
                sigma = 4 * grid.resolution  # range deviation: localization weight 1/17, under the prior's odds
                scan = self._floor_scan(distance, sigma * HEIGHT / (HEIGHT**2 + distance**2), kind=kind)
                place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
                observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05,
                                   stop_range=stop_range)
                point, far_point = (distance, 0.0), (distance + 2 * sigma, 0.0)
                self.assertFalse(np.isfinite(observed.prior_sigma).any() or observed.verified.any()
                                 or observed.wall_moat.any())
                self.assertEqual(bool(observed.ray_stop[grid.cell(*far_point)]), expected)
                self.assertFalse(observed.ray_stop[grid.cell(*point)])  # the measured range is ambiguous floor
                self.assertEqual(bool(observed.ray_stop.any()), expected)

    def test_ray_stop_closes_wall_only_gain_and_leaves_navigation_unchanged(self):
        # E-R2-1/E-R2-4 (implementation/PLAN.md:90,93): the mask only stops hypothetical gain rays.
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.05, turn_radius=0.3)
        x, _ = grid.centres()
        face = np.zeros(grid.shape, bool)
        face[grid.cell(0.6, 0)[0], :] = True
        empty = np.zeros(grid.shape, bool)
        rays = RayMap(x < 0.6, empty, np.full(grid.shape, np.nan), empty,
                      {"place-0": pose}, {}, "place-0", "place-0", ray_stop=face)
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, stopped = mapper.update_rays(MapHistory(), pose, inputs, rays)
        _, leaking = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, ray_stop=None))
        self.assertEqual(stopped.envelope, leaking.envelope)
        self.assertEqual(stopped.needs, leaking.needs)
        self.assertEqual(stopped.graph.places, leaking.graph.places)
        self.assertEqual([f.frontier_id for f in stopped.graph.frontiers],
                         [f.frontier_id for f in leaking.graph.frontiers])
        self.assertTrue(leaking.graph.frontiers)
        self.assertTrue(all(f.status == "open" and f.expected_gain > 0 for f in leaking.graph.frontiers))
        self.assertTrue(all(f.status != "open" and f.expected_gain <= 0 for f in stopped.graph.frontiers))

    def test_joined_oblique_wall_faces_leave_no_gap_between_samples(self):
        # Sparse columns on an oblique wall place face samples more than a cell apart. Every cell the measured
        # segment between two joined samples passes through is a face cell, so no gain ray passes between them.
        # An unjoined pair (a jamb: depth jump over MAX_JUMP) is never bridged.
        from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import segment_cells
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import visible_floor_trace

        grid = FloorGrid(4, 4, 0.025)
        normal, offset = 0.4, 0.7
        bearings = np.linspace(-0.5, 0.5, 17)
        columns = [ColumnPrior(b, math.atan2(HEIGHT, offset / math.cos(b - normal)), 0.0005, 8, 0, False)
                   for b in bearings]
        boundary = BoundaryPrior(tuple(columns), (), (), OPTICS.epoch)
        fan = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(fan, np.full(len(bearings), PRIOR)), optics=OPTICS,
                    image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        stops = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05,
                        stop_range=GAIN_RANGE).ray_stop
        ends = endpoints(scan, HEIGHT, OPTICS, far=3)
        self.assertTrue(ends.joins.all())
        gaps = np.hypot(*np.diff(ends.points, axis=0).T)
        self.assertGreater(gaps.max(), 1.5 * grid.resolution)  # samples alone would leave holes
        # Expected faces from the constructed wall: each column's true range plus two range deviations, where the
        # deviation of a ground intersection at elevation e is angular_sigma * HEIGHT / sin(e)**2.
        ranges = offset / np.cos(bearings - normal)
        far = ranges + 2 * 0.0005 * (HEIGHT**2 + ranges**2) / HEIGHT
        faces = np.column_stack((far * np.cos(bearings), far * np.sin(bearings)))
        self.assertTrue(np.all(np.hypot(*faces.T) > np.hypot(*ends.points.T)))  # displaced outward along each column
        for k in range(len(faces) - 1):
            chain = segment_cells(grid, faces[k], faces[k + 1])
            self.assertTrue(stops.ravel()[chain].all())
            i, j = np.divmod(chain, grid.shape[1])
            self.assertEqual(len(chain) - 1, np.ptp(i) + np.ptp(j))  # a 4-connected run of cells
        xs, zs = grid.centres()
        beyond = xs * math.cos(normal) + zs * math.sin(normal) > offset + 2 * grid.resolution
        view = GridView(0.8, 0.05, 1.5)
        for crossing in (False, True):
            floor = visible_floor_trace(grid, stops, view, x=0, z=0, heading=0.0, crossing=crossing)[0]
            self.assertFalse(beyond.ravel()[floor].any())
        # A jamb is not bridged: the pair across the depth jump is not joined, and no face cell lies between.
        jamb = [ColumnPrior(b, math.atan2(HEIGHT, 0.7 if b < 0 else 1.0), 0.0005, 8, 0, False)
                for b in (-0.06, -0.02, 0.02, 0.06)]
        fan = floor_columns(BoundaryPrior(tuple(jamb), (), (), OPTICS.epoch), OPTICS, far=3, height=HEIGHT,
                            image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(fan, np.full(4, PRIOR)), optics=OPTICS, image_size=IMAGE_SIZE)
        ends = endpoints(scan, HEIGHT, OPTICS, far=3)
        self.assertEqual(ends.joins.tolist(), [True, False, True])
        stops = project(grid, (Keyframe("place-0", Pose(), (0,) * 9, (scan,)),), height=HEIGHT, optics=OPTICS,
                        far=3, radius=0.05, stop_range=GAIN_RANGE).ray_stop
        jamb_ranges = np.array([0.7, 0.7, 1.0, 1.0])
        jamb_bearings = np.array([-0.06, -0.02, 0.02, 0.06])
        jamb_far = jamb_ranges + 2 * 0.0005 * (HEIGHT**2 + jamb_ranges**2) / HEIGHT
        faces = np.column_stack((jamb_far * np.cos(jamb_bearings), jamb_far * np.sin(jamb_bearings)))
        between = segment_cells(grid, faces[1], faces[2])
        inner = np.setdiff1d(between, np.concatenate([segment_cells(grid, p, p) for p in faces[1:3]]))
        self.assertTrue(inner.size)
        self.assertFalse(stops.ravel()[inner].any())

    def test_gain_seen_marks_only_the_centre_imaged_ring_and_only_in_planning(self):
        # The imaged floor keeps a square only when its far corner is supported. The gain-only bit keeps the
        # cells whose centre is supported but whose square is not, with the same limits, near check and fan.
        grid = FloorGrid(4, 4, 0.025)
        scan = Scan(Pose(), 1, encode_columns(
            floor_columns(corner_prior(Pose()), OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE),
            np.full(65, PRIOR)), optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        plain = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        marked = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05, gain_floor=True)
        for name in ("free", "verified", "footprint", "zero_parallax", "traversed_centres", "prior_free",
                     "wall_moat", "ray_stop"):
            np.testing.assert_array_equal(getattr(plain, name), getattr(marked, name), err_msg=name)
        np.testing.assert_array_equal(np.isfinite(plain.prior_sigma), np.isfinite(marked.prior_sigma))
        self.assertFalse(plain.gain_seen.any())
        self.assertTrue(marked.gain_seen.any())
        known = marked.free | marked.prior_free | marked.verified | np.isfinite(marked.prior_sigma)
        self.assertFalse((marked.gain_seen & known).any())
        # Every marked cell touches the imaged floor: it is the ring the far-corner test left, not new floor.
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import within_radius
        self.assertFalse((marked.gain_seen & ~within_radius(marked.prior_free, 1.5 * grid.resolution,
                                                            grid.resolution)).any())
        # Nothing behind the walls of the room is marked.
        xs, zs = grid.centres()
        self.assertFalse((marked.gain_seen & ((xs > 0.85) | (zs > 0.40) | (zs < -0.36))).any())

    def test_gain_seen_changes_gain_only_never_navigation(self):
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.05, turn_radius=0.3)
        x, _ = grid.centres()
        empty = np.zeros(grid.shape, bool)
        rays = RayMap(x < 0.6, empty, np.full(grid.shape, np.nan), empty,
                      {"place-0": pose}, {}, "place-0", "place-0")
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, counted = mapper.update_rays(MapHistory(), pose, inputs, rays)
        _, seen = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, gain_seen=x >= 0.6))
        self.assertEqual(seen.envelope, counted.envelope)
        self.assertEqual(seen.needs, counted.needs)
        self.assertEqual(seen.graph.places, counted.graph.places)
        self.assertEqual([f.frontier_id for f in seen.graph.frontiers], [f.frontier_id for f in counted.graph.frontiers])
        self.assertTrue(counted.graph.frontiers)
        self.assertTrue(all(f.status == "open" and f.expected_gain > 0 for f in counted.graph.frontiers))
        self.assertTrue(all(f.status != "open" and f.expected_gain <= 0 for f in seen.graph.frontiers))

    def _empty_look_case(self):
        # A corridor of floor ends in an unknown pocket that walls enclose; nothing in the pocket ever returns.
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.05, turn_radius=0.3)
        x, z = grid.centres()
        floor = (x > -0.3) & (x < 0.6) & (abs(z) < 0.3)
        pocket = (x >= 0.6) & (x < 0.9) & (abs(z) < 0.3)
        moat = pocket & (x >= 0.8) & (abs(z) < 0.05)
        seen = pocket & (x < 0.65) & (abs(z) < 0.05)
        rays = RayMap(floor, ~(floor | pocket), np.full(grid.shape, np.nan), np.zeros(grid.shape, bool),
                      {"place-0": pose}, {}, "place-0", "place-0", wall_moat=moat, gain_seen=seen)
        stands = [MapPose(0.3, side, 0.0) for side in (-0.15, 0.0, 0.15)]
        looks = tuple((tick, stands[(tick - 1) % 3]) for tick in range(1, 10))
        return grid, pose, mapper, rays, looks, (pocket & ~moat & ~seen)

    def test_repeated_empty_looks_stop_counting_only_those_cells_and_never_change_navigation(self):
        grid, pose, mapper, rays, looks, blank = self._empty_look_case()
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        plain_history, plain = mapper.update_rays(MapHistory(), pose, inputs, rays)
        history, looked = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, looks=looks))
        occluders = ~(rays.free | blank | rays.wall_moat | rays.gain_seen)
        expected = np.zeros(blank.size, int)
        for _tick, stand in looks:
            trace = visible_floor_trace(grid, occluders, mapper.frontiers.gain_view,
                                        x=stand.x, z=stand.z, heading=stand.heading, crossing=True)[0]
            expected[trace[blank.ravel()[trace]]] += 1
        # Each look counts once on the unknown, evidence-free cells its own gain trace reached, and nowhere else.
        np.testing.assert_array_equal(history.empty_looks.ravel(), expected)
        self.assertTrue((expected[blank.ravel()] >= 3).all())
        self.assertEqual(history.last_look, 9)
        self.assertIsNone(plain_history.empty_looks)
        # A later build that sees the same scans again does not count them twice.
        again, _ = mapper.update_rays(history, pose, inputs, replace(rays, looks=looks))
        np.testing.assert_array_equal(again.empty_looks, history.empty_looks)
        # Gain only: navigation, places and frontier identities are the same; the looked-at pocket offers no gain.
        self.assertEqual(looked.envelope, plain.envelope)
        self.assertEqual(looked.needs, plain.needs)
        self.assertEqual(looked.graph.places, plain.graph.places)
        self.assertEqual([f.frontier_id for f in looked.graph.frontiers], [f.frontier_id for f in plain.graph.frontiers])
        self.assertTrue(plain.graph.frontiers)
        self.assertTrue(all(f.status == "open" and f.expected_gain > 0 for f in plain.graph.frontiers))
        self.assertTrue(all(f.status != "open" and f.expected_gain <= 0 for f in looked.graph.frontiers))

    def test_empty_looks_below_the_limit_or_disabled_leave_gain_unchanged(self):
        _grid, pose, mapper, rays, looks, _blank = self._empty_look_case()
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, plain = mapper.update_rays(MapHistory(), pose, inputs, rays)
        gains = [(f.frontier_id, f.status, f.expected_gain) for f in plain.graph.frontiers]
        # Two looks, however placed, leave every count under the limit.
        _, below = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, looks=looks[:2]))
        self.assertEqual([(f.frontier_id, f.status, f.expected_gain) for f in below.graph.frontiers], gains)
        with patch(f"{frontiers_module.__name__}.EMPTY_LOOK_LIMIT", None):
            _, disabled = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, looks=looks))
        self.assertEqual([(f.frontier_id, f.status, f.expected_gain) for f in disabled.graph.frontiers], gains)

    def test_seed_jumps_blind_band_into_frustum_instead_of_trapping_on_spawn_island(self):
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.08, turn_radius=0.3)
        x, z = grid.centres()
        prior = (x > 0.18) & (x < 1.2) & (abs(z) < 0.5)
        empty = np.zeros(grid.shape, bool)
        traversed = empty.copy()
        traversed[grid.cell(0, 0)] = True
        rays = RayMap(empty, empty, np.full(grid.shape, np.nan), empty,
                      {"place-0": pose}, {}, "place-0", "place-0", traversed_centres=traversed, prior_free=prior)
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, rays)
        self.assertTrue(estimate.graph.frontiers)
        self.assertTrue(all(f.status == "open" and math.isfinite(f.reach_cost) and f.x > 0.18
                            for f in estimate.graph.frontiers))

    @staticmethod
    def _floor_scan(distance, angular_sigma, *, prior=8, odds=0, kind=PRIOR):
        boundary = BoundaryPrior((ColumnPrior(0, math.atan2(HEIGHT, distance), angular_sigma, prior, 0, False),),
                                 (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        raw = encode_columns(columns, np.array([kind]), Samples(np.array([odds]), np.ones(1)))
        return Scan(Pose(), 1, raw, optics=OPTICS, image_size=IMAGE_SIZE)

    def test_prior_free_covers_imaged_span_without_blind_band_or_wall_overshoot(self):
        grid = FloorGrid(4, 4, 0.025)
        angular_sigma = 0.05 * HEIGHT / (HEIGHT**2 + 1)
        boundary = BoundaryPrior((ColumnPrior(0, math.atan2(HEIGHT, 1), angular_sigma, 8, 0, False),),
                                 (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.array([PRIOR])), optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observation = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        for distance in (0.3, 0.5, 0.7, 0.86):
            with self.subTest(distance=distance):
                self.assertTrue(observation.prior_free[grid.cell(distance, 0)])
        for distance in (0.02, float(columns.near[0]) - grid.resolution, 0.8875, 0.92, 1.05):
            with self.subTest(distance=distance):
                self.assertFalse(observation.prior_free[grid.cell(distance, 0)])
        self.assertFalse(observation.free.any())

    def test_prior_floor_at_jamb_respects_nearer_bracketing_column(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior(
            tuple(ColumnPrior(angle, math.atan2(HEIGHT, distance), 0.001, 8, 0, False)
                  for angle, distance in ((-0.02, 1.5), (0.01, 0.7))),
            (), (), OPTICS.epoch,
        )
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.array([PRIOR, PRIOR])),
                    optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertTrue(observed.prior_free[grid.cell(0.6375, -0.0125)])
        self.assertFalse(observed.prior_free[grid.cell(0.8375, -0.0125)])

    def test_prior_floor_centre_must_be_inside_the_camera_fan(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior(
            tuple(ColumnPrior(angle, math.atan2(HEIGHT, 1.5), 0.001, 8, 0, False)
                  for angle in (-0.04, 0.04)),
            (), (), OPTICS.epoch,
        )
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.full(2, PRIOR)),
                    optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertFalse(observed.prior_free[grid.cell(0.8125, 0.0375)])
        self.assertTrue(observed.prior_free[grid.cell(0.9875, 0.0375)])

        uncertain = replace(place, scans=(replace(scan, floor_heading_margin=0.01),))
        observed = project(grid, (uncertain,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertFalse(observed.prior_free[grid.cell(0.9875, 0.0375)])

    def test_prior_floor_near_jamb_requires_support_across_pose_uncertainty(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior(
            tuple(ColumnPrior(angle, math.atan2(HEIGHT, distance), 0.001, 8, 0, False)
                  for angle, distance in ((-0.4, 1.5), (-0.04, 1.5), (0.03, 0.7), (0.4, 0.7))),
            (), (), OPTICS.epoch,
        )
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        scan = Scan(Pose(), 1, encode_columns(columns, np.full(4, PRIOR)),
                    optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        nominal = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        uncertain = replace(place, scans=(replace(scan, floor_heading_margin=0.08),))
        cautious = project(grid, (uncertain,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        candidate = grid.cell(0.8375, -0.0375)
        self.assertTrue(nominal.prior_free[candidate])
        self.assertFalse(cautious.prior_free[candidate])
        self.assertTrue(cautious.prior_free[grid.cell(0.6125, -0.0125)])

    def test_place_relative_floor_opens_jamb_and_keeps_clearance_fusion_absolute(self):
        slam = KeyframeTopometricSlam(footprint_radius=0.05)
        grid = slam.grid
        boundary = BoundaryPrior(
            tuple(ColumnPrior(angle, math.atan2(HEIGHT, distance), 0.001, 8, 0, False)
                  for angle, distance in ((-0.4, 1.5), (-0.04, 1.5), (0.03, 0.7), (0.4, 0.7))),
            (), (), OPTICS.epoch,
        )
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        rays = np.array([[1, -0.045, -HEIGHT / 1.2]])
        tracks = TrackBearings(rays, rays, np.ones(1))
        floor = encode_floor(columns, tracks, Samples(np.array([2 * B]), np.array([3])),
                             far=3, scale=1, resolution=grid.resolution)
        covariance = tuple(np.diag([0.01 ** 2, 0.005 ** 2, 0.04 ** 2]).ravel())
        scan = Scan(Pose(), 1, encode_columns(columns, np.full(4, PRIOR)), optics=OPTICS,
                    floor_rays=floor, floor_optics=OPTICS, image_size=IMAGE_SIZE,
                    floor_position_margin=0.02, floor_heading_margin=0.08)
        place = Keyframe("place-0", Pose(), covariance, (scan,))
        inputs = UnderstandingInputs(1, 1, None, None, None, None, None)
        state = replace(_initial_state(inputs), places=(place,), height=HEIGHT, optics=OPTICS)
        _, absolute = slam._fuse(state)
        state, _ = slam._build_graph(state, inputs, columns, Calibration(OPTICS, KINEMATICS, False, (), ()))
        tracked = grid.cell(0.8375, -0.0375)
        untracked = grid.cell(0.8375, -0.0875)
        self.assertTrue(state.planning_fusion.observations.free[tracked])
        self.assertTrue(state.planning_fusion.observations.prior_free[untracked])
        self.assertFalse(state.fusion.observations.free[tracked])
        self.assertFalse(state.fusion.observations.prior_free[untracked])
        self.assertEqual(slam.belief_raster(state).observed[tracked], FREE)
        with patch.object(slam, "_fuse_planning", side_effect=AssertionError):
            before = slam._envelope(replace(state, fusion=absolute, planning_fusion=None))
            after = slam._envelope(state)
        self.assertEqual(before, after)

        revisit = replace(scan, floor_position_margin=math.hypot(0.02, 0.03),
                          floor_heading_margin=math.hypot(0.08, 0.12))
        residual = replace(scan, floor_position_margin=0.03, floor_heading_margin=0.12)
        settings = dict(height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        relative = project(grid, (replace(place, scans=(revisit,)),), place_relative=True, **settings)
        expected = project(grid, (replace(place, scans=(residual,)),), **settings)
        for layer in ("free", "prior_free", "wall_moat"):
            np.testing.assert_array_equal(getattr(relative, layer), getattr(expected, layer))
        self.assertFalse(relative.free[tracked])

    def test_prior_floor_cannot_erase_verified_wall_or_contact(self):
        fusion = Fusion.empty((1, 3))
        fusion.prior_floor[:] = 10
        fusion.imaged_floor[:] = True
        fusion.parallax[0, 0] = A + 1
        fusion.contact[0, 1] = 1
        observed = fusion.observations()
        np.testing.assert_array_equal(observed.verified[0], [True, True, False])
        np.testing.assert_array_equal(observed.prior_free[0], [False, False, True])

    def test_floor_track_verifies_column_segment_without_crossing_elevated_track(self):
        grid = FloorGrid(4, 4, 0.025)
        boundary = BoundaryPrior((ColumnPrior(0, math.atan2(HEIGHT, 1.5), 0.001, 8, 0, False),),
                                 (), (), OPTICS.epoch)
        columns = floor_columns(boundary, OPTICS, far=3, height=HEIGHT, image_size=IMAGE_SIZE)
        rays = np.array([[1, 0, -HEIGHT / distance] for distance in (0.65, 0.8, 1.2)])
        tracks = TrackBearings(rays, rays, np.ones(3))
        samples = Samples(np.array([2 * B, 0, 2 * B]), np.array([3, 0, 3]),
                          elevated=np.array([False, True, False]))
        floor = encode_floor(columns, tracks, samples, far=3, scale=1, resolution=grid.resolution)
        scan = Scan(Pose(), 1, encode_columns(columns, np.array([PRIOR])),
                    optics=OPTICS, floor_rays=floor, floor_optics=OPTICS, image_size=IMAGE_SIZE)
        place = Keyframe("place-0", Pose(), (0,) * 9, (scan,))
        observed = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertTrue(observed.free[grid.cell(0.4, 0)])
        self.assertTrue(observed.free[grid.cell(0.6, 0)])
        self.assertFalse(observed.free[grid.cell(0.02, 0)])
        self.assertFalse(observed.free[grid.cell(0.85, 0)])
        without_guard = encode_floor(columns, tracks, replace(samples, elevated=None),
                                     far=3, scale=1, resolution=grid.resolution)
        place = replace(place, scans=(replace(scan, floor_rays=without_guard),))
        unguarded = project(grid, (place,), height=HEIGHT, optics=OPTICS, far=3, radius=0.05)
        self.assertTrue(unguarded.free[grid.cell(0.85, 0)])

    def test_kappa_abstention_suppresses_new_and_retained_visual_evidence(self):
        calibration = Calibration(OPTICS, KINEMATICS, False, (), (), camera_height_tau=HEIGHT)
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        slam = KeyframeTopometricSlam(footprint_radius=0.1)
        initial = UnderstandingInputs(1, 0, corner_prior(Pose()), None, None, None, None)
        known, _ = slam.update(None, initial, calibration=calibration, contacts=contacts, clearance=None)
        self.assertTrue(np.isfinite(slam._project(known).prior_sigma).any())
        for missing in (None, replace(calibration, camera_height_tau=None)):
            state, estimate = slam.update(known, replace(initial, frame_index=2, timestamp_ms=100),
                                          calibration=missing, contacts=contacts, clearance=None)
            self.assertIsNone(state.evidence)
            projected = slam._project(state)
            self.assertFalse(projected.free.any())
            self.assertFalse(np.isfinite(projected.prior_sigma).any())
            self.assertTrue(all(source == "abstain" for source in estimate.envelope.provenance))
            self.assertTrue(estimate.aperture_limited)

    def test_origin_fix_matches_place_zero_and_reports_freshness(self):
        calib = Calibration(OPTICS, KINEMATICS, False, (), (), camera_height_tau=HEIGHT)
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        slam = KeyframeTopometricSlam(footprint_radius=0.1)
        initial = UnderstandingInputs(1, 0, corner_prior(Pose()), None, None, None, None)
        state, estimate = slam.update(None, initial, calibration=calib, contacts=contacts, clearance=None)
        self.assertTrue(estimate.origin_fix.valid)
        self.assertEqual(estimate.origin_fix.source, "graph")
        expected = Pose(0.023, 0.009, 0.026)
        # Supply a nearby geometric view and an intentionally incomplete control interval.
        step = replace(initial, frame_index=2, timestamp_ms=100, boundary=corner_prior(expected))
        state, estimate = slam.update(state, step, calibration=calib, contacts=contacts, clearance=None)
        fix = estimate.origin_fix
        self.assertTrue(fix.valid)
        self.assertEqual((fix.source, fix.age), ("ray_registration", 0))
        np.testing.assert_allclose((fix.x, fix.z, fix.heading), (expected.x, expected.z, expected.heading), atol=0.008)
        # Odometry carries the registration for ORIGIN_FIX_CARRY decisions without one; docking may use it that
        # long. Then the graph pose returns.
        for frame in range(3, 4 + ORIGIN_FIX_CARRY):
            lost = replace(step, frame_index=frame, timestamp_ms=100 * (frame - 1), boundary=None)
            state, estimate = slam.update(state, lost, calibration=calib, contacts=contacts, clearance=None)
            carried = estimate.origin_fix
            self.assertTrue(carried.valid)
            if frame - 2 <= ORIGIN_FIX_CARRY:
                self.assertEqual((carried.source, carried.age), ("ray_registration", frame - 2))
                np.testing.assert_allclose((carried.x, carried.z, carried.heading), (fix.x, fix.z, fix.heading),
                                           atol=1e-9)
                self.assertIs(dock_fix(carried, FIX_MAX_AGE), carried)
            else:
                self.assertEqual((carried.source, carried.age), ("graph", frame - 2))
                self.assertIsNone(dock_fix(carried, FIX_MAX_AGE))

    def test_origin_fix_carry_applies_odometry_to_the_registered_pose(self):
        calib = Calibration(OPTICS, KINEMATICS, False, (), (), camera_height_tau=HEIGHT)
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        slam = KeyframeTopometricSlam(footprint_radius=0.1)
        initial = UnderstandingInputs(1, 0, corner_prior(Pose()), None, None, None, None)
        state, _ = slam.update(None, initial, calibration=calib, contacts=contacts, clearance=None)
        step = replace(initial, frame_index=2, timestamp_ms=100, boundary=corner_prior(Pose(0.023, 0.009, 0.026)))
        state, estimate = slam.update(state, step, calibration=calib, contacts=contacts, clearance=None)
        fix = estimate.origin_fix
        self.assertEqual((fix.source, fix.age), ("ray_registration", 0))
        # Say the graph pose was 0.4 rad and 0.1 off when the fix registered.
        then = Pose(0.1, -0.05, 0.4)
        state = replace(state, pose=then, origin_registration=(then, fix))
        # Turn while driving, with no view to register: the carried fix moves as odometry says, in its own frame.
        turning = replace(step, frame_index=3, timestamp_ms=400, boundary=None,
                          controls=(application(100, 0.5, -1),))
        state, estimate = slam.update(state, turning, calibration=calib, contacts=contacts, clearance=None)
        carried, now = estimate.origin_fix, state.pose
        self.assertEqual((carried.source, carried.age), ("ray_registration", 1))
        turn = now.heading - then.heading
        moved = np.array((now.x - then.x, now.z - then.z))
        self.assertGreater(abs(turn), 0.05)
        self.assertGreater(np.linalg.norm(moved), 0.05)
        expected = np.array((fix.x, fix.z)) + rotation(fix.heading - then.heading) @ moved
        np.testing.assert_allclose((carried.x, carried.z), expected, atol=1e-9)
        self.assertAlmostEqual(carried.heading, math.remainder(fix.heading + turn, math.tau), places=9)

    def test_origin_registers_against_the_start_view_not_a_later_visit(self):
        calib = Calibration(OPTICS, KINEMATICS, False, (), (), camera_height_tau=HEIGHT)
        contacts = Contacts((), Progress(1, 0, 0, False), RiskBudget(0, 0, 0, 0, 0, 0), 0)
        slam = KeyframeTopometricSlam(footprint_radius=0.1)
        initial = UnderstandingInputs(1, 0, corner_prior(Pose()), None, None, None, None)
        state, _ = slam.update(None, initial, calibration=calib, contacts=contacts, clearance=None)
        origin = state.places[0]
        start = origin.scans[0]
        # A later visit archived the start view under a drifted pose. It is nearer to the vehicle than the start.
        revisit = replace(start, tick=50, pose=Pose(0.03, 0.01, 0.03))
        origin = replace(origin, scans=(revisit, start))
        state = replace(state, places=(origin, *state.places[1:]))
        expected = Pose(0.023, 0.009, 0.026)
        nearest = _reference(origin, expected, HEIGHT, OPTICS, before_tick=60)
        first = _first_reference(origin, HEIGHT, OPTICS, before_tick=60)
        np.testing.assert_array_equal(first.points, _first_reference(replace(origin, scans=(start,)), HEIGHT, OPTICS,
                                                                     before_tick=60).points)
        self.assertFalse(np.allclose(nearest.points, first.points))
        step = replace(initial, frame_index=60, timestamp_ms=100, boundary=corner_prior(expected))
        _, estimate = slam.update(state, step, calibration=calib, contacts=contacts, clearance=None)
        fix = estimate.origin_fix
        self.assertEqual((fix.source, fix.age), ("ray_registration", 0))
        np.testing.assert_allclose((fix.x, fix.z, fix.heading), (expected.x, expected.z, expected.heading), atol=0.008)

    def test_origin_information_gate_keeps_a_two_sigma_stop_inside_the_slack_return(self):
        # 2 sigma of the weakest direction plus the dock box stays inside the slack return, in tau and in radians.
        for limit, box in zip(SLACK_RETURN, DOCK_BOX):
            self.assertLessEqual(2 / math.sqrt(ORIGIN_MIN_INFORMATION) + box, limit + 1e-12)
        self.assertAlmostEqual(2 / math.sqrt(ORIGIN_MIN_INFORMATION) + DOCK_BOX[0], SLACK_RETURN[0])
        self.assertLess(ORIGIN_MIN_INFORMATION, MIN_INFORMATION)
        # A corner seen as itself: the fit's information scales as 1 / sigma**2.
        x = np.linspace(0, 0.8, 17)
        points = np.vstack((np.column_stack((x, np.zeros_like(x))), np.column_stack((0.8 * np.ones(16), x[1:]))))
        connected = np.ones(len(points) - 1, dtype=bool)

        def fit(sigma, **gate):
            contour = Contour(points, np.full(len(points), sigma), connected)
            return register(contour, contour, Pose(), **gate)

        unit = fit(0.01)
        weakest = 1 / float(np.linalg.eigvalsh(unit.covariance)[-1])  # information of the weakest direction
        bound = (SLACK_RETURN[0] - DOCK_BOX[0]) / 2  # largest one-sigma the slack return allows
        for ratio, admitted in ((0.9, True), (1.1, False)):
            # Scale sigma so the weakest direction's one sigma is ratio * bound.
            sigma = 0.01 * ratio * bound * math.sqrt(weakest)
            with self.subTest(ratio=ratio):
                candidate = fit(sigma, min_information=ORIGIN_MIN_INFORMATION)
                two_sigma = 2 * math.sqrt(float(np.linalg.eigvalsh(candidate.covariance)[-1]))
                self.assertAlmostEqual(two_sigma, 2 * ratio * bound, places=6)
                self.assertEqual(candidate.valid, admitted)
                self.assertFalse(fit(sigma).valid)  # the general gate is the strict return's
        self.assertTrue(unit.valid)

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
        self.assertTrue(estimate.envelope.zero_parallax[front])
        partial = replace(rays, zero_parallax=np.zeros(grid.shape, bool))
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, partial)
        self.assertEqual(estimate.envelope.provenance[front], "prior_only")
        self.assertFalse(estimate.envelope.zero_parallax[front])
        self.assertEqual(estimate.envelope.provenance[0], "abstain")
        self.assertEqual(estimate.envelope.tau[0], 1.5)

        occupied[hit] = True
        no_prior = np.full(grid.shape, np.nan)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, replace(rays, prior_sigma=no_prior))
        self.assertEqual(estimate.envelope.provenance[front], "parallax_verified")

    def test_ray_envelope_bridges_two_sigma_moat_to_prior_wall(self):
        grid = FloorGrid(4, 4, 0.025)
        pose = MapPose(0, 0, 0)
        mapper = MapPipeline(grid, pose, view=GridView(1.6, 0.12, 1.5), full_speed=1, radius=0.06, turn_radius=0.3)
        x, z = grid.centres()
        empty = np.zeros(grid.shape, bool)
        supported = (x < 0.7) & (x > -0.15) & (abs(z) < 0.25)
        prior = np.where((x >= 0.8) & (x < 0.825) & (abs(z) < 0.25), 0.05, np.nan)
        rays = RayMap(empty, empty, prior, empty, {"place-0": pose}, {}, "place-0", "place-0",
                      zero_parallax=empty, prior_free=supported)
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, rays)
        front = estimate.envelope.bearings.index(0.0)
        self.assertEqual(estimate.envelope.provenance[front], "prior_only")
        self.assertTrue(estimate.envelope.zero_parallax[front])
        self.assertGreater(estimate.envelope.tau[front], 0.7)
        shorter = replace(rays, prior_free=supported & (x < 0.5))
        _, estimate = mapper.update_rays(MapHistory(), pose, inputs, shorter)
        self.assertLess(estimate.envelope.tau[front], 0.5)

    def test_multiframe_track_anchor_accumulates_baseline_across_frames(self):
        motion = Pose(0.02, 0.0, 0.0)
        angles = np.array((-0.015, 0.0, 0.015))
        direction = np.column_stack((np.cos(angles), np.sin(angles)))
        anchors = ()
        evidence = None
        for step in range(1, 5):
            pose = Pose(0.02 * step, 0.0, 0.0)
            prev_pose = Pose(0.02 * (step - 1), 0.0, 0.0)
            curr_pts = np.column_stack((0.9 * direction, np.full(len(angles), 0.32 - HEIGHT)))
            prev_world = motion.points(curr_pts[:, :2])
            prev_pts = np.column_stack((prev_world, curr_pts[:, 2]))
            tracks = TrackBearings(
                prev_pts / np.linalg.norm(prev_pts[:, :2], axis=1)[:, None],
                curr_pts / np.linalg.norm(curr_pts[:, :2], axis=1)[:, None],
                np.ones(len(angles)),
                track_ids=np.arange(len(angles), dtype=np.int64),
            )
            res = arbitrate(
                np.array([0.0]), np.array([0.9]), np.array([0.01]), np.array([True]),
                pose=pose, motion=motion, height=HEIGHT, tracks=tracks,
                evidence=evidence, anchors=anchors, prev_pose=prev_pose, tick=step,
            )
            anchors = res.anchors
            evidence = res.evidence
        self.assertEqual(len(anchors), len(angles))
        self.assertGreater(evidence.weight[0], W_min)

    def test_project_incremental_matches_fresh_project_and_algebraic_moat(self):
        from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import project_incremental
        grid = FloorGrid(4, 4, 0.025)
        scan1 = self._floor_scan(0.8, 0.008, prior=8, odds=2 * A)
        scan2 = replace(self._floor_scan(1.1, 0.008, prior=8, odds=0), pose=Pose(0.2, 0.0, 0.0), tick=2)
        p1 = (Keyframe("place-0", Pose(), (0,) * 9, (scan1,)),)
        obs1, cache1 = project_incremental(None, grid, p1, height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        p2 = (Keyframe("place-0", Pose(), (0,) * 9, (scan1, scan2)),)
        obs2, cache2 = project_incremental(cache1, grid, p2, height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        fresh = project(grid, p2, height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        np.testing.assert_array_equal(obs2.verified, fresh.verified)
        np.testing.assert_array_equal(obs2.free, fresh.free)
        np.testing.assert_array_equal(obs2.wall_moat, fresh.wall_moat)
        np.testing.assert_array_equal(obs2.prior_free, fresh.prior_free)
        # Dropping a scan keeps what it saw: its floor and wall moat stay in the map.
        obs_drop, _ = project_incremental(cache2, grid, p1, height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        self.assertFalse(np.array_equal(obs2.prior_free, obs1.prior_free))
        np.testing.assert_array_equal(obs_drop.prior_free, obs2.prior_free)
        np.testing.assert_array_equal(obs_drop.wall_moat, obs2.wall_moat)
        # Unlocalized very high-sigma prior does not emit wall moat.
        far_blurry = self._floor_scan(2.5, 0.08, prior=8, odds=0)
        obs_blurry = project(grid, (Keyframe("place-0", Pose(), (0,) * 9, (far_blurry,)),),
                             height=HEIGHT, optics=OPTICS, far=3.0, radius=0.05)
        self.assertFalse(obs_blurry.wall_moat.any())

    def test_project_incremental_fuses_a_revisit_scan_without_replaying_the_rest(self):
        from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import raster
        grid = FloorGrid(4, 4, 0.025)
        scan1 = self._floor_scan(0.8, 0.008, prior=8, odds=2 * A)
        scan2 = replace(self._floor_scan(1.1, 0.008, prior=8, odds=0), pose=Pose(0.2, 0.0, 0.0), tick=2)
        revisit = replace(self._floor_scan(0.9, 0.008, prior=8, odds=2 * A), pose=Pose(0.0, 0.1, 0.3), tick=3)
        covariance = tuple(np.diag([0.01 ** 2, 0.01 ** 2, 0.02 ** 2]).ravel())
        scan2 = replace(scan2, floor_position_margin=0.02, floor_heading_margin=0.04)
        second = Keyframe("place-1", Pose(0.3, 0, 0), covariance, (scan2,))
        before = (Keyframe("place-0", Pose(), (0,) * 9, (scan1,)), second)
        # Returning to place-0 stores a scan ahead of place-1's in the retained order.
        after = (Keyframe("place-0", Pose(), (0,) * 9, (scan1, revisit)), second)
        for place_relative in (False, True):
            with self.subTest(place_relative=place_relative):
                settings = dict(height=HEIGHT, optics=OPTICS, far=3, radius=0.05, place_relative=place_relative)
                _, cache = project_incremental(None, grid, before, **settings)
                with patch.object(raster, "_apply_scan", wraps=raster._apply_scan) as applied:
                    observed, cache = project_incremental(cache, grid, after, **settings)
                self.assertEqual(applied.call_count, 1)
                fresh = project(grid, after, **settings)
                thinned, _ = project_incremental(cache, grid, before, **settings)
                for layer in ("verified", "free", "footprint", "prior_free", "wall_moat"):
                    np.testing.assert_array_equal(getattr(observed, layer), getattr(fresh, layer))
                    np.testing.assert_array_equal(getattr(thinned, layer), getattr(fresh, layer))

    def test_place_revisit_handles_small_radius_without_hopping_walls(self):
        slam = KeyframeTopometricSlam(footprint_radius=0.0207)
        scan = Scan(Pose(), 1)
        p0 = Keyframe("place-0", Pose(0.0, 0.0, 0.0), (0,) * 9, (scan,))
        p1 = Keyframe("place-1", Pose(0.35, 0.0, 0.0), (0,) * 9, (scan,))
        state = replace(_initial_state(UnderstandingInputs(1, 0, None, None, None, None, None)),
                        places=(p0, p1), current="place-1", last_safe="place-1", portals=(("place-0", "place-1", 1),))
        # Within MIN_KEYFRAME_TRAVEL (0.15) of linked place-0, revisit succeeds even though 1.5*radius=0.031 < 0.12.
        revisited = slam._record(state, Pose(0.12, 0.0, 0.0), np.eye(3) * 0.01, Scan(Pose(), 2), overlap=0.2)
        self.assertEqual(revisited.current, "place-0")

    def test_record_deduplicates_turns_and_revisits_and_bounded_keeps_sole_room_scans(self):
        from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import _new_acquisition
        slam = KeyframeTopometricSlam(footprint_radius=0.0207, max_map_bytes=72 * 1024)
        base = _initial_state(UnderstandingInputs(1, 0, None, None, None, None, None))
        turned = slam._record(base, Pose(0.0, 0.0, 0.6), np.eye(3) * 0.01, Scan(Pose(), 2, rays=b"r"), overlap=0.0)
        self.assertEqual(len(turned.places), 1)

        s1 = Scan(Pose(0.0, 0.0, 0.0), 1, rays=b"a")
        s2 = Scan(Pose(0.2, 0.0, 0.0), 2, rays=b"b")
        s3 = Scan(Pose(0.01, 0.0, 0.01), 3, rays=b"c")
        self.assertFalse(_new_acquisition(s3, (s1, s2)))

        # _bounded removes the dense redundant scan in place-1 before touching the sole non-ref scan in place-0.
        big_rays = b"x" * 1200
        p0 = Keyframe("place-0", Pose(0.0, 0.0, 0.0), (0,) * 9, (
            Scan(Pose(0.0, 0.0, 0.0), 1, rays=big_rays),
            Scan(Pose(0.1, 0.0, 0.0), 2, rays=big_rays),
        ))
        p1 = Keyframe("place-1", Pose(0.3, 0.0, 0.0), (0,) * 9, (
            Scan(Pose(0.0, 0.0, 0.0), 3, rays=big_rays),
            Scan(Pose(0.01, 0.0, 0.0), 4, rays=big_rays),
            Scan(Pose(0.015, 0.0, 0.0), 5, rays=big_rays),
        ))
        thinned = slam._bounded((p0, p1))
        self.assertEqual(len(thinned[0].scans), 2)
        self.assertLess(len(thinned[1].scans), 3)
