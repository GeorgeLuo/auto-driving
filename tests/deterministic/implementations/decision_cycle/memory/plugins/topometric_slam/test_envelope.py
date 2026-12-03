"""Check the native polar provider with raw ray records and known geometry."""

from dataclasses import replace
import math
import unittest
from unittest.mock import patch

import numpy as np

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import envelope
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import Pose
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import FLAT, PRIOR, VERIFIED
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    EVIDENCE_SCALE, FLOOR, RAY, SCALE, Keyframe, Scan, _FloorBounds,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

HEIGHT, FAR, RADIUS = 0.2, 3.0, 0.08
OPTICS = Optics(300, 0, 0.2, 0, (0.0,) * 16, 3)
IMAGE_SIZE = (640, 480)
FORWARD = envelope.ENVELOPE_BEARINGS // 2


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
        Pose(), (_place(*scans),), height=height, optics=optics, far=FAR, radius=RADIUS, scale=1, tick=1,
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
        nearby = _view(angles, 1.7, 0.001, FLOOR, pose=Pose(0.06, 0, 0), tick=2)
        for kind, sigma in ((PRIOR, 0.12), (VERIFIED, 0.02)):
            with self.subTest(kind=kind):
                old = _view(angles, 0.64, sigma, kind)
                result, _ = _build(old, nearby, _path())
                if kind == PRIOR:
                    self.assertGreater(result.tau[FORWARD], 0.64)
                else:
                    self.assertEqual(result.provenance[FORWARD], "parallax_verified")
                    self.assertLess(result.tau[FORWARD], 0.64)

    def test_polar_visibility_respects_blind_band_and_bridges_wall_moat(self):
        angles = np.linspace(-0.9, 0.9, 65)
        scan = _view(angles, 0.65, 0.08, PRIOR)
        cold, needs = _build(scan)
        self.assertEqual(cold.provenance[FORWARD], "abstain")
        self.assertTrue(any(need.bearing == 0 and need.excitation == "rotational_sweep" for need in needs))
        presence = envelope.polar_floor_mask(
            np.array(((0.11, 0), (0.39, 0), (0.60, 0))), (_place(scan),),
            height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1,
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
                Pose(), places, height=HEIGHT, optics=OPTICS, far=FAR, radius=RADIUS, scale=1, tick=200,
            )
        self.assertEqual(project.call_count, 1)
        self.assertEqual(len(result.tau), envelope.ENVELOPE_BEARINGS)
