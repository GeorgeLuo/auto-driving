"""Synthetic checks for the optional run 6 fitter, independent of the recording."""
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools/fit'))
from estimate import MOTION, Registration, command_intervals, replay, wrapped_delta
from geometry import NATIVE, Clearance, Observations, Scene, document


class FitTests(unittest.TestCase):
    def test_landmark_beyond_pinhole_edge_is_visible_in_distorted_image(self):
        marks = {'anchors': {'corner': ['bed', 0, 0, 0, 0]}, 'segments': {},
                 'frames': {'0': {'seed': [0, 0, 0], 'frameId': 'test',
                                  'marks': {'corner': [600, 240]}, 'outsideRight': ['corner']}}}
        reg = Registration(Scene(marks), Observations(marks))
        camera = reg.scene.map['camera']
        camera.update(height=.1, pitchDownRadians=0, verticalFovDegrees=90, barrelDistortion=.5)
        # At unit depth, 1.5 m sideways projects 360 px from the pinhole centre.
        reg.points = np.array([[1., .1, 1.5]])
        pixels, in_raster, _ = reg.projection(reg.obs.seeds)
        self.assertTrue(in_raster[0])
        self.assertAlmostEqual(reg.outside_errors(reg.obs.seeds)[0], 640 - pixels[0, 0])
        camera['barrelDistortion'] = 0
        self.assertFalse(reg.projection(reg.obs.seeds)[1][0])
        self.assertEqual(reg.outside_errors(reg.obs.seeds)[0], 0)
        camera['fisheyeFovDegrees'] = 119
        with self.assertRaisesRegex(ValueError, 'fisheyeFovDegrees'):
            reg.projection(reg.obs.seeds)

    def test_bumper_rounding_and_heading(self):
        scene = Scene({'anchors': {}})
        geometry = dict(coreHalfLength=.2, coreHalfWidth=.1, corner=.05, solids=[
            dict(id='box', x=0, z=0, rotation=0, width=.6, depth=.4, circular=False),
            dict(id='post', x=1, z=0, rotation=0, width=.1, depth=.1, circular=True)])
        clearance = Clearance(scene, geometry)
        poses = np.array([[.54, .34, 0], [.53, .33, 0], [1, .2, 0], [1, .2, np.pi/2]])
        # The first two poses pass and hit the same corner respectively.
        depth = clearance.penetrations(poses)
        np.testing.assert_allclose(depth.max(axis=1), [0, .05 - .03*np.sqrt(2), 0, .1], atol=1e-12)
        x = clearance.limits[0] - .2
        edge = clearance.penetrations(np.array([[x, 0, 0], [x, 0, np.pi/2]]))
        np.testing.assert_allclose(edge[:, -2], [.05, 0], atol=1e-12)

    @unittest.skipUnless(MOTION.is_file(), 'build native-fit-motion to check fitted contacts')
    def test_native_room_openings_and_annotated_contacts(self):
        marks = document(NATIVE / 'tools/fit/run6-marks.json')
        reg = Registration(Scene(marks), Observations(marks))
        bed = reg.scene.placements[reg.scene.names.index('bed')]
        self.assertIsNotNone(reg.feasible(0, bed))
        foot = next(p for p in reg.clearance.solids if p['id'] == 'bed' and p['circular'])
        self.assertIsNone(reg.feasible(0, np.array([foot['x'], foot['z'], 0.])))
        poses = np.array([reg.feasible(i, reg.obs.seeds[i]) for i in reg.contacts])
        self.assertEqual(poses.shape, (3, 3))
        tick = [[dict(throttle=1, steering=0, steps=1)] for _ in poses]
        np.testing.assert_allclose(replay(tick, poses, 1), poses, rtol=0, atol=1e-9)
        retreat = replay(tick, poses, -1)
        self.assertTrue((np.linalg.norm(retreat[:, :2] - poses[:, :2], axis=1) > .01).all())

    def test_short_report_intervals_accumulate_into_physics_ticks(self):
        command = {'authority': {'authorized_output': {'throttle': .2, 'steering': 0}}}
        records = [{'report': {'timestamp_ms': ms, 'cycle': {'action': command}}}
                   for ms in (0, 40, 80, 120)]
        with patch('estimate.document', side_effect=records):
            group, = command_intervals([Path(str(i)) for i in range(4)], [0, 3], 10)
        self.assertEqual([cmd['steps'] for cmd in group], [0, 1, 0])

    def test_yaw_prior_crosses_pi(self):
        a = np.array([0, 0, np.pi - .01])
        b = np.array([0, 0, -np.pi + .01])
        self.assertAlmostEqual(wrapped_delta(a, b)[2], -.02)


if __name__ == '__main__':
    unittest.main()
