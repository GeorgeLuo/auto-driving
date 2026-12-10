"""Check the native polar provider with raw ray records and known geometry."""

from dataclasses import replace
import math
import time
import unittest
from unittest.mock import patch

import numpy as np

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import envelope
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import Pose
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import FLAT, PRIOR, VERIFIED
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    EVIDENCE_SCALE, FLOOR, FLOOR_RAY, RAY, SCALE, Keyframe, MappedFloor, Scan, _FloorBounds, project,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

HEIGHT, FAR, RADIUS = 0.2, 3.0, 0.08
OPTICS = Optics(300, 0, 0.2, 0, (0.0,) * 16, 3)
IMAGE_SIZE = (640, 480)
FORWARD = envelope.ENVELOPE_BEARINGS // 2
GRID = FloorGrid(12.0, 12.0)
# A map with nothing fused, so each test sees only the floor its scans show.
UNMAPPED = MappedFloor(GRID, project(GRID, (), height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS))


def _view(
    angles: np.ndarray, distance: float, sigma: float, label: int, *, pose: Pose = Pose(), tick: int = 1,
) -> Scan:
    raw = np.zeros(len(angles), dtype=RAY)
    raw["bearing"] = np.rint(angles * SCALE)
    raw["elevation"] = round(math.atan2(HEIGHT, distance) * SCALE)
    raw["sigma"] = round(sigma * HEIGHT / (HEIGHT**2 + distance**2) * SCALE)
    raw["prior"] = (8 if label != FLOOR else -8) * EVIDENCE_SCALE
    raw["kind"] = label
    return Scan(pose, tick, raw.tobytes(), optics=OPTICS, image_size=IMAGE_SIZE)


def _path(reach: float = 0.27) -> Scan:
    # A second viewpoint has already traversed the blind band.
    x, z = np.meshgrid(np.arange(0, reach, 0.04), np.arange(-0.20, 0.21, 0.04))
    footprint = (SCALE * np.column_stack((x.ravel(), z.ravel()))).astype("<i2").tobytes()
    return Scan(Pose(), 0, footprint=footprint)


def _place(*scans: Scan) -> Keyframe:
    return Keyframe("place-0", Pose(), (0,) * 9, scans)


def _build(*scans: Scan, height: float = HEIGHT, optics: Optics = OPTICS):
    return envelope.build_polar_envelope(
        Pose(), (_place(*scans),), height=height, optics=optics, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, tick=1,
    )


class PolarEnvelopeTests(unittest.TestCase):
    def test_polar_envelope_preserves_sprt_verified_walls_and_ignores_flat(self):
        angles = np.linspace(-0.9, 0.9, 65)
        prior = _view(angles, 0.45, 0.02, PRIOR)
        raw = np.frombuffer(prior.rays, dtype=RAY).copy()
        raw["kind"][angles > 0.15] = VERIFIED
        raw["kind"][angles < -0.15] = FLAT
        combined, _ = _build(replace(prior, rays=raw.tobytes()), _path())
        left, right = FORWARD + 6, FORWARD - 6
        self.assertEqual(combined.provenance[left], "parallax_verified")
        self.assertEqual(combined.provenance[FORWARD], "prior_only")
        self.assertAlmostEqual(combined.sigma[FORWARD], 0.02, places=3)
        self.assertEqual(combined.provenance[right], "abstain")

    def test_sharp_closer_view_attenuates_stale_distant_prior_wall_but_not_verified(self):
        angles = np.linspace(-0.9, 0.9, 65)
        nearby = _view(angles, 1.7, 0.001, FLOOR, pose=Pose(0.21, 0, 0), tick=2)
        for kind, sigma in ((PRIOR, 0.12), (VERIFIED, 0.02)):
            with self.subTest(kind=kind):
                old = _view(angles, 0.64, sigma, kind)
                result, _ = _build(old, nearby, _path(0.42))
                if kind == PRIOR:
                    self.assertGreater(result.tau[FORWARD], 0.64)
                else:
                    self.assertEqual(result.provenance[FORWARD], "parallax_verified")
                    self.assertLess(result.tau[FORWARD], 0.64)

    def test_polar_visibility_respects_blind_band_and_bridges_wall_moat(self):
        angles = np.linspace(-0.9, 0.9, 65)
        scan = _view(angles, 0.65, 0.04, PRIOR)
        cold, needs = _build(scan)
        self.assertEqual(cold.provenance[FORWARD], "abstain")
        self.assertTrue(any(need.bearing == 0 and need.excitation == "rotational_sweep" for need in needs))
        presence = envelope.polar_floor_mask(
            np.array(((0.11, 0), (0.39, 0), (0.60, 0))), (_place(scan),),
            height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, pose=Pose(),
        )
        np.testing.assert_array_equal(presence[0], [False, False, False])
        np.testing.assert_array_equal(presence[1], [False, True, False])
        supported, _ = _build(scan, _path())
        self.assertEqual(supported.provenance[FORWARD], "prior_only")

    def test_pose_margin_erodes_flat_wall_support(self):
        bearings = np.linspace(-0.5, 0.5, 31)
        support = _FloorBounds(bearings, np.ones_like(bearings), 0.05, 0)
        # These points are away from depth jumps and the edge of the fan.
        valid = support.supported(np.zeros(2), np.array((0.92, 0.95)), np.array((0.9325, 0.9625)))
        np.testing.assert_array_equal(valid, [True, False])

    def test_polar_envelope_reprojects_on_optics_epoch_and_kappa_change(self):
        scan = _view(np.linspace(-0.9, 0.9, 65), 0.55, 0.008, VERIFIED)
        original = scan.rays
        before, _ = _build(scan, _path())
        changed_pitch, _ = _build(scan, _path(), optics=replace(OPTICS, epoch=OPTICS.epoch + 1, pitch=0.28))
        changed_height, _ = _build(scan, _path(0.56), height=2 * HEIGHT)
        self.assertLess(changed_pitch.tau[FORWARD], before.tau[FORWARD])
        self.assertGreater(changed_height.tau[FORWARD], before.tau[FORWARD])
        self.assertEqual(scan.rays, original)

    def test_polar_envelope_stays_fast_with_many_redundant_scans(self):
        scan = _view(np.linspace(-0.9, 0.9, 65), 0.5, 0.008, PRIOR)
        places = tuple(Keyframe(f"place-{i}", Pose(0.0001 * i, 0, 0), (0,) * 9,
                                tuple(replace(scan, tick=10 * i + j) for j in range(10)))
                       for i in range(20))
        with patch.object(envelope, "endpoints", wraps=envelope.endpoints) as project:
            result, _ = envelope.build_polar_envelope(
                Pose(), places, height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, tick=200,
            )
        self.assertEqual(project.call_count, 1)
        self.assertEqual(len(result.tau), envelope.ENVELOPE_BEARINGS)

    def test_verified_wall_and_verified_floor_bridge_moat_without_abstain(self):
        angles = np.linspace(-0.9, 0.9, 65)
        wall = _view(angles, 0.70, 0.08, VERIFIED)
        result, _ = _build(wall, _path(0.40))
        self.assertEqual(result.provenance[FORWARD], "parallax_verified")
        self.assertAlmostEqual(result.sigma[FORWARD], 0.08, places=3)

    def test_distant_high_sigma_prior_cannot_override_closer_sharp_or_verified_wall(self):
        angles = np.linspace(-0.9, 0.9, 65)
        prior = _view(angles, 1.00, 0.30, PRIOR, tick=1)
        verified = _view(angles, 0.95, 0.02, VERIFIED, pose=Pose(0.09, 0, 0), tick=2)
        result, _ = _build(prior, verified, _path(0.80))
        self.assertEqual(result.provenance[FORWARD], "parallax_verified")
        self.assertAlmostEqual(result.sigma[FORWARD], 0.02, places=3)
        self.assertNotEqual(result.provenance[FORWARD], "prior_only")

    def test_scan_window_deduplicates_scans_with_floor_rays(self):
        scan = _view(np.linspace(-0.2, 0.2, 5), 1.0, 0.02, PRIOR)
        floor = np.zeros(4, dtype=FLOOR_RAY)
        scans = tuple(replace(scan, tick=i, floor_rays=floor.tobytes(), floor_optics=OPTICS) for i in range(100))
        places = tuple(Keyframe(f"place-{k}", Pose(), (0,) * 9, scans[5 * k:5 * k + 5]) for k in range(20))
        visible, tracks, _ = envelope._scan_window(Pose(), places, FAR, RADIUS)
        self.assertLessEqual(len(visible), envelope.MAX_VIS_VIEWS)
        self.assertLessEqual(len(tracks), envelope.MAX_FLOOR_TRACK_SCANS)
        self.assertEqual(len(visible), 1)
        self.assertEqual(len(tracks), 1)

    def test_distant_prior_wall_is_not_dropped_into_abstain(self):
        wall = _view(np.linspace(-0.9, 0.9, 65), 2.0, 0.12, PRIOR)
        result, _ = _build(wall, _path())
        self.assertEqual(result.provenance[FORWARD], "prior_only")
        self.assertAlmostEqual(result.sigma[FORWARD], 0.12, delta=0.003)

    def test_sharp_close_prior_supersedes_noisy_distant_prior_on_same_wall(self):
        angles = np.linspace(-0.9, 0.9, 65)
        noisy = _view(angles, 1.25, 0.25, PRIOR)
        sharp = _view(angles, 1.05, 0.02, PRIOR, pose=Pose(0.23, 0, 0), tick=2)
        result, _ = _build(noisy, sharp, _path(0.5))
        self.assertEqual(result.provenance[FORWARD], "prior_only")
        self.assertAlmostEqual(result.sigma[FORWARD], 0.02, delta=0.002)

    def test_verified_wall_at_hallway_range_bridges_own_moat_and_publishes_sigma(self):
        wall = _view(np.linspace(-0.9, 0.9, 65), 1.2, 0.06, VERIFIED)
        result, _ = _build(wall, _path())
        self.assertEqual(result.provenance[FORWARD], "parallax_verified")
        self.assertAlmostEqual(result.sigma[FORWARD], 0.06, delta=0.002)

    def test_translated_view_supports_only_the_floor_it_imaged(self):
        angles = np.linspace(-0.9, 0.9, 65)
        current = _view(angles, 1.6, 0.01, PRIOR, tick=3)
        previous = _view(angles, 1.6, 0.01, PRIOR, pose=Pose(-0.13, 0, 0), tick=2)
        occluded = _view(angles, 0.20, 0.005, PRIOR, pose=previous.pose, tick=2)
        point = np.array([[0.105, 0.0]])  # in the current camera's blind band
        for scans, expected in (((current,), False), ((previous, current), True), ((occluded, current), False)):
            with self.subTest(expected=expected, prior_views=len(scans) - 1):
                verified, imaged = envelope.polar_floor_mask(
                    point, (_place(*scans),), height=HEIGHT, optics=OPTICS, far=FAR,
                    radius=RADIUS, scale=1, mapped=UNMAPPED, pose=Pose(),
                )
                self.assertEqual(imaged.item(), expected)
                self.assertFalse(verified.item())

    def test_stored_view_margin_is_the_uncertainty_added_since_its_acquisition(self):
        angles = np.linspace(-0.9, 0.9, 65)
        current = _view(angles, 1.6, 0.01, PRIOR, tick=3)
        previous = replace(_view(angles, 1.6, 0.01, PRIOR, pose=Pose(-0.13, 0, 0), tick=2), floor_position_margin=0.2)
        point = np.array([[0.105, 0.0]])  # in the current camera's blind band, 0.235 from the previous camera
        # Absolute 0.2 widens the test past the fan; a vehicle as uncertain as the scan shares all of it; a vehicle
        # 0.3 uncertain is 0.22 apart from it.
        for margins, expected in ((None, False), ((0.2, 0.0), True), ((0.3, 0.0), False)):
            with self.subTest(margins=margins):
                _, imaged = envelope.polar_floor_mask(
                    point, (_place(previous, current),), height=HEIGHT, optics=OPTICS, far=FAR,
                    radius=RADIUS, scale=1, mapped=UNMAPPED, pose=Pose(), margins=margins,
                )
                self.assertEqual(imaged.item(), expected)

    def test_turn_does_not_evict_blind_band_history(self):
        history = _view(np.linspace(-0.9, 0.9, 65), 1.0, 0.02, FLOOR, pose=Pose(-0.25, 0, 0))
        turn = [Scan(Pose(0, 0, yaw), tick) for tick, yaw in enumerate(
            np.linspace(0, math.tau, 25, endpoint=False), start=2,
        )]
        places = (_place(history, *turn),)
        visible, _, _ = envelope._scan_window(Pose(), places, FAR, RADIUS)
        self.assertLessEqual(len(visible), 16)
        self.assertIn(history, [scan for _, scan in visible])
        _, imaged = envelope.polar_floor_mask(
            np.array(((0.1, 0.0),)), places, height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, pose=Pose(),
        )
        self.assertTrue(imaged[0])

    def test_wall_gap_bridges_against_a_wall_whose_floor_is_known(self):
        # Beside a wall, unknown floor next to the path stops travel at once (unknown 0),
        # but the floor up to the wall 0.14 away is known on each bearing.
        rings, count = envelope._rings(FAR), envelope.ENVELOPE_BEARINGS
        far = np.full(count, FAR)
        limits = envelope._ObstacleLimits(far, far, np.full(count, 0.14), np.full(count, 0.01),
                                          np.zeros(count, bool), np.full(count, envelope.SIGMA))
        for floor_known, expected in ((rings <= 0.10, FAR), (np.zeros(len(rings), bool), 0.0)):
            with self.subTest(floor_known=bool(floor_known.any())):
                known = np.tile(floor_known, (count, 1))
                floor = envelope._PolarFloor(rings, np.zeros(count), np.zeros_like(known), False, known)
                unknown = envelope._without_wall_moat(floor, limits, far=FAR, radius=RADIUS, scale=1)
                np.testing.assert_array_equal(unknown, np.full(count, expected))

    def test_mapped_floor_counts_only_near_the_vehicle(self):
        # The map saw floor ahead of place-0; the vehicle now faces away from it.
        history = _view(np.linspace(-0.9, 0.9, 65), 1.0, 0.02, FLOOR, pose=Pose(-0.25, 0, 0))
        mapped = MappedFloor(GRID, project(GRID, (_place(history),), height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS))
        facing_away = Pose(0, 0, math.pi)
        current = _view(np.linspace(-0.9, 0.9, 65), 1.6, 0.01, PRIOR, pose=facing_away, tick=3)
        points = np.array(((-0.1, 0.0), (0.1, 0.0), (0.4, 0.6), (0.5, 0.0)))
        np.testing.assert_array_equal(mapped.at(points)[0], [True, True, True, True])
        for remembered, expected in ((UNMAPPED, [False, False, False, False]), (mapped, [True, True, False, False])):
            with self.subTest(mapped=remembered is mapped):
                _, imaged = envelope.polar_floor_mask(
                    points, (_place(current),), height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1,
                    mapped=remembered, pose=facing_away,
                )
                np.testing.assert_array_equal(imaged, expected)

    def test_polar_envelope_uncached_latency_under_budget(self):
        angles = np.linspace(-0.9, 0.9, 65)
        scan = _view(angles, 1.2, 0.02, PRIOR)
        floor = np.zeros(16, dtype=FLOOR_RAY)
        floor["bearing"] = np.rint(np.linspace(-0.4, 0.4, 16) * SCALE)
        floor["elevation"] = round(math.atan2(HEIGHT, 1.0) * SCALE)
        floor["odds"] = round(-8 * EVIDENCE_SCALE)
        floor["weight"] = round(8 * EVIDENCE_SCALE)
        # Each recorded decision carries a short traversed path, sampled at simulator frames.
        footprint = np.column_stack((np.linspace(-0.04, 0, 5) * SCALE, np.zeros(5))).astype("<i2").tobytes()
        places = []
        for place in range(20):
            group = []
            for step in range(10):
                pose = Pose(0.20 * place, 0.20 * step, 0.0)
                group.append(replace(
                    scan, tick=10 * place + step, pose=pose, floor_rays=floor.tobytes(), floor_optics=OPTICS,
                    footprint=footprint,
                ))
            places.append(Keyframe(f"place-{place}", Pose(), (0,) * 9, tuple(group)))
        places = tuple(places)
        envelope.build_polar_envelope(
            Pose(), places, height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, tick=1,
        )
        # Use CPU time here so parallel test scheduling does not count as envelope work.
        # The uncached replay reports wall-clock latency.
        elapsed_ms = []
        for tick in range(2, 7):
            start = time.process_time()
            envelope.build_polar_envelope(
                Pose(), places, height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, mapped=UNMAPPED, tick=tick,
            )
            elapsed_ms.append((time.process_time() - start) * 1000)
        self.assertLess(max(elapsed_ms), 10.0)
        self.assertLess(float(np.median(elapsed_ms)), 5.0)

    def test_coarse_verified_wall_is_attenuated_without_erasing_near_sharp_wall(self):
        angles = np.linspace(-0.9, 0.9, 65)
        coarse_verified = _view(angles, 1.30, 0.14, VERIFIED, tick=1)
        sharp_floor = _view(angles, 2.20, 0.002, FLOOR, pose=Pose(0.25, 0, 0), tick=2)
        attenuated, _ = _build(coarse_verified, sharp_floor, _path(0.60))
        self.assertGreater(attenuated.tau[FORWARD], 1.30)

        # A sharper verified wall 0.05 behind a near verified wall must not erase the near wall.
        near_wall = _view(angles, 0.70, 0.02, VERIFIED, tick=1)
        far_wall = _view(angles, 0.75, 0.01, VERIFIED, tick=2)
        preserved, _ = _build(near_wall, far_wall, _path(0.40))
        self.assertEqual(preserved.provenance[FORWARD], "parallax_verified")
        self.assertLess(preserved.tau[FORWARD], 0.70)

    def test_small_body_attenuates_coarse_verified_wall_with_sharper_floor_support(self):
        angles = np.linspace(-0.9, 0.9, 65)
        sharp_floor = _view(angles, 2.20, 0.002, FLOOR, pose=Pose(0.25, 0, 0), tick=2)
        floor_views = envelope._views([(sharp_floor.pose, sharp_floor)], HEIGHT, OPTICS, FAR, 1)
        for sigma, views, blocked in ((0.05, [], True), (0.05, floor_views, False), (0.02, floor_views, True)):
            with self.subTest(sigma=sigma, floor=bool(views)):
                wall = _view(angles, 1.30, sigma, VERIFIED)
                limits = envelope._obstacle_clearance(
                    Pose(), [(wall.pose, wall)], views, height=HEIGHT, optics=OPTICS, far=FAR, radius=0.0207, scale=1,
                )
                if blocked:
                    self.assertLess(limits.verified[FORWARD], 1.30)
                else:
                    self.assertEqual(limits.verified[FORWARD], FAR)

    def test_halo_endpoints_block_the_facing_half_plane(self):
        for kind, limit in ((PRIOR, "prior"), (VERIFIED, "verified")):
            for distance in (1.2 * RADIUS, 0.5 * RADIUS):
                with self.subTest(kind=kind, distance=distance):
                    scan = _view(np.array([0.0]), distance, 0.02, kind)
                    limits = envelope._obstacle_clearance(
                        Pose(), [(scan.pose, scan)], [], height=HEIGHT, optics=OPTICS,
                        far=FAR, radius=RADIUS, scale=1,
                    )
                    expected = np.where(envelope.DIRECTIONS[:, 0] > 1e-12, 0.0, FAR)
                    if distance < RADIUS:
                        expected.fill(0.0)
                    np.testing.assert_array_equal(getattr(limits, limit), expected)

    def test_contact_on_body_edge_leaves_reverse_bearing_open(self):
        contact = Scan(Pose(), 1, contacts=np.zeros(2, dtype="<i2").tobytes())
        reverse_path = replace(_path(0.60), pose=Pose(0.0, 0.0, math.pi))
        result, _ = _build(contact, reverse_path)
        self.assertEqual(result.provenance[FORWARD], "contact_verified")
        self.assertEqual(result.tau[FORWARD], 0.0)
        self.assertGreater(result.tau[0], RADIUS)

    def test_visible_scans_preserves_trailing_and_surround_views_with_large_radius(self):
        angles = np.linspace(-0.9, 0.9, 65)
        # Trailing scan behind current pose at 0.037 (< 0.12 radius) must survive dedup.
        trailing = _view(angles, 0.80, 0.01, PRIOR, pose=Pose(-0.037, 0, 0), tick=1)
        current = _view(angles, 0.80, 0.01, PRIOR, pose=Pose(0.0, 0, 0), tick=2)
        visible = envelope._visible_scans([(current.pose, current), (trailing.pose, trailing)], radius=0.12)
        self.assertIn(trailing, [scan for _, scan in visible])

        # Many straight-line scans must not evict an orthogonal heading view from the 16-scan window.
        side_scan = _view(angles, 0.80, 0.01, PRIOR, pose=Pose(0.05, 0.0, math.pi / 2), tick=1)
        straight = [
            (Pose(0.25 * i, 0.0, 0.0), _view(angles, 0.80, 0.01, PRIOR, pose=Pose(0.25 * i, 0.0, 0.0), tick=i + 2))
            for i in range(25)
        ]
        nearby = list(reversed([(side_scan.pose, side_scan), *straight]))
        window = envelope._visible_scans(nearby, radius=0.02)
        self.assertEqual(len(window), envelope.MAX_VIS_VIEWS)
        self.assertIn(side_scan, [scan for _, scan in window])

    def test_small_radius_corridor_is_not_clipped_by_coarse_initial_ring(self):
        rings = envelope._rings(FAR)
        self.assertAlmostEqual(float(rings[0]), 0.025)
        known = np.zeros((envelope.ENVELOPE_BEARINGS, len(rings)), dtype=bool)
        known[:, 0] = True
        known[np.abs(envelope.BEARINGS) <= 0.7, :10] = True
        boundary = envelope._unknown_boundary(known, rings, 0.0207)
        dirs, rad = np.nonzero(boundary)
        edge = rings[rad]
        half_step = 0.5 * np.diff(rings, prepend=0.0)[rad]
        barrier = envelope.DIRECTIONS[dirs] * np.maximum(0.0207, edge - half_step)[:, None]
        reach, _ = envelope._travel(barrier, 0.0207, FAR)
        self.assertGreater(reach[FORWARD], 0.20)

    def test_unknown_floor_at_the_body_edge_blocks_only_the_half_plane_facing_it(self):
        rings = envelope._rings(FAR)
        for radius in (0.0207, 0.0173):  # the nominal body and P2's smaller one
            for bearing in range(envelope.ENVELOPE_BEARINGS):
                known = np.ones((envelope.ENVELOPE_BEARINGS, len(rings)), dtype=bool)
                known[bearing, 0] = False
                reach = envelope._unknown_reach(known, rings, radius, FAR)
                away = (bearing + envelope.ENVELOPE_BEARINGS // 2) % envelope.ENVELOPE_BEARINGS
                self.assertLess(reach[bearing], 1e-6, (radius, bearing))
                self.assertGreater(reach[away], 0.5 * FAR, (radius, bearing))

    def test_a_point_inside_the_body_blocks_every_direction(self):
        reach, _ = envelope._travel(np.array([[0.01, 0.0]]), 0.0207, FAR)
        self.assertTrue(np.all(reach < 1e-6))
