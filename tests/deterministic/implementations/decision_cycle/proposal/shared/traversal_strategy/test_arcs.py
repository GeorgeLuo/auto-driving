import math
import unittest
from dataclasses import replace
from itertools import product

from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    Arc, Driving, best_arc, clear_travel, committed_arc, drive_toward, dubins, path_to_point, path_to_pose, pose_on_arc,
    steering_curvature, steering_for_curvature, sweep_command, to_go,
)
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, envelope


def integrate(start, word, segments, radius):
    """Integrate constant steering with midpoint steps in the original frame."""
    x, y, heading = start
    for turn, length in zip(word, segments, strict=True):
        steps = max(1, math.ceil(length / 0.002))
        travel = radius * length / steps
        yaw = {"L": 1, "S": 0, "R": -1}[turn] * length / steps
        for _ in range(steps):
            x += travel * math.cos(heading + yaw / 2)
            y += travel * math.sin(heading + yaw / 2)
            heading += yaw
    return x, y, heading


class ArcTests(unittest.TestCase):
    def test_explore_commit_releases_an_immediate_cusp_but_holds_a_continuing_leg(self):
        forward = Arc(0.0, 1, 0.5, (0.5, 0.0, 0.0))
        reverse = Arc(0.0, -1, 0.5, (-0.5, 0.0, 0.0))
        arcs = [forward, reverse]
        options = dict(radius=0.5, driving=Driving(), clearance=None, committed=-1)
        self.assertEqual(committed_arc(arcs, (0.5, 0.0), None, dwell_complete=False, **options), (reverse, -1))
        self.assertEqual(committed_arc(arcs, (0.5, 0.0), None, dwell_complete=True, **options), (forward, 1))
        # Both can stop within tolerance. The extra reverse cost is inside the release band.
        self.assertEqual(committed_arc(arcs, (0.01, 0.0), None, dwell_complete=True, **options), (reverse, -1))
        self.assertEqual(committed_arc([forward], (0.5, 0.0), None, dwell_complete=False, **options), (forward, 1))

    def test_both_sweep_directions_turn_camera_toward_the_goal_or_observed_flank(self):
        for direction, side in product((1, -1), (1, -1)):
            bearing = 0.0 if direction == 1 else math.pi
            need = EpistemicNeed("parallax_at", "rotational_sweep", bearing, 1, "moderate_speed", 1, 0.15)
            clearance = envelope(0.0)
            tau = tuple(0.2 if math.isclose(angle, side * math.pi / 36) else 0.0
                        for angle in clearance.bearings)
            seam = contract(envelope=replace(clearance, tau=tau))
            for goal in ((direction * 0.3, side * 0.2), (0.0, 0.0)):
                with self.subTest(bearing=bearing, side=side, goal=goal):
                    command = sweep_command(seam, need, goal=goal, creep=0.15)
                    curvature = steering_curvature(command.steering, seam.kinematics)
                    _, _, heading = pose_on_arc(curvature, command.throttle * 0.1)
                    self.assertGreater(direction * command.throttle, 0)
                    self.assertGreater(side * heading, 0)

    def test_dubins_segments_reach_the_requested_pose_including_tight_turns(self):
        start = (0.25, -0.5, 0.23)
        radius = 0.6
        words = set()
        for x, y, heading in product((-1.0, 0.2, 1.7), (-1.5, 0.1, 1.2), (-2.4, 0.0, 1.9)):
            goal = (x, y, heading)
            word, segments = dubins(start, goal, radius)
            words.add(word)
            end_x, end_y, end_heading = integrate(start, word, segments, radius)
            self.assertAlmostEqual(end_x, x, places=5)
            self.assertAlmostEqual(end_y, y, places=5)
            self.assertAlmostEqual(math.remainder(end_heading - heading, math.tau), 0, places=8)
        self.assertEqual(words, {"LSL", "RSR", "LSR", "RSL", "RLR", "LRL"})

    def test_point_path_outside_turning_circles_agrees_with_sampled_arrival_headings(self):
        start = (0.2, -0.4, 0.6)
        radius = 0.5
        for point in ((1.8, 0.9), (-0.4, -0.9), (-0.5, 0.5), (1.6, -0.9)):
            with self.subTest(point=point):
                sampled = min(path_to_pose(start, (*point, math.tau * i / 1440), radius) for i in range(1440))
                length = path_to_point(start, point, radius)
                self.assertLessEqual(length, sampled + 1e-9)
                self.assertAlmostEqual(length, sampled, delta=0.005)

    def test_steering_round_trip_between_nonlinear_calibration_samples(self):
        kinematics = replace(contract().kinematics, steering_curve=(2.0, 0.8, 0.0, -0.6, -2.0))
        for steering in (-1.0, -0.64, -0.5, -0.1, 0.0, 0.15, 0.5, 0.73, 1.0):
            with self.subTest(steering=steering):
                curvature = steering_curvature(steering, kinematics)
                self.assertAlmostEqual(steering_for_curvature(curvature, kinematics), steering)
        self.assertAlmostEqual(steering_curvature(-0.75, kinematics), 1.4)

    def test_clear_travel_respects_uncertainty_margin_and_curve(self):
        limited = envelope(0.34, sigma=0.04)
        travel, end = clear_travel(limited, 0, 1, length=1, z_score=2, margin=0.02)
        self.assertAlmostEqual(travel, 0.20)
        self.assertAlmostEqual(end[0], 0.20)
        travel, end = clear_travel(envelope(0.40), 2, -1, length=0.5, z_score=0)
        self.assertAlmostEqual(travel, 0.40)
        self.assertLess(end[0], 0)
        self.assertGreater(end[1], 0)
        self.assertAlmostEqual(end[2], -0.8)

    def test_goal_ahead_prefers_forward_and_goal_just_behind_prefers_reverse(self):
        seam = contract()
        ahead = drive_toward(seam, (0.6, 0.0), Driving(), eps=0.02)
        behind = drive_toward(seam, (-0.16, 0.0), Driving(), eps=0.02)
        self.assertGreater(ahead.throttle, 0)
        self.assertLess(behind.throttle, 0)
        self.assertAlmostEqual(ahead.steering, 0)
        self.assertAlmostEqual(behind.steering, 0)

    def test_cusp_is_paid_only_when_switching_direction(self):
        pose, point = (0, 0, 0), (-0.2, 0)
        continuing = to_go(pose, point, None, 0.5, 1.5, moving=-1, cusp=0.18)
        switching = to_go(pose, point, None, 0.5, 1.5, moving=1, cusp=0.18)
        self.assertAlmostEqual(continuing, 0.3)
        self.assertAlmostEqual(switching - continuing, 0.18)

    def test_best_arc_does_not_clamp_goals_beyond_turn_circumference(self):
        radius = 0.28
        point = (2.0, 2.0)  # > math.tau * radius (~1.76)
        candidates = [
            Arc(0.0, 1, 0.5, pose_on_arc(0.0, 0.5)),
            Arc(1.0 / radius, 1, 0.5, pose_on_arc(1.0 / radius, 0.5)),
            Arc(-1.0 / radius, 1, 0.5, pose_on_arc(-1.0 / radius, 0.5)),
        ]
        chosen = best_arc(candidates, point, None, radius=radius, min_travel=0.05,
                          reverse_weight=1.5, moving=1, cusp=0.18)
        self.assertIsNotNone(chosen)
        self.assertGreater(chosen.curvature, 0.0)
