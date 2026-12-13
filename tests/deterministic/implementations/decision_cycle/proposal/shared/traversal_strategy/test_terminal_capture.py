"""Terminal dock capture: a committed-direction leg that ends and brakes in the stop box."""

from dataclasses import replace
import math
import unittest

from implementations.decision_cycle.proposal.plugins.homing.plugin import DOCK_KEY, DockCommit, Homing
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    STEP,
    Arc,
    Capture,
    PolarClearance,
    StopBox,
    _applied_path,
    _fallback_commits,
    arcs,
    dock_drive,
    held_setup,
    outward_setup,
    pose_on_arc,
    reaches_box,
    terminal_capture,
    terminal_leg,
)
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, mission

CONFIG = MissionConfig()
BOX = StopBox(CONFIG.dock_position, CONFIG.dock_heading, CONFIG.dock_radius + CONFIG.dock_position)
DOCKING = Homing().docking
KINEMATICS = contract().kinematics


def _sampled(view):
    return arcs(KINEMATICS, view, horizon=DOCKING.horizon, count=DOCKING.count, z_score=2.0, reverse=True)


def _rear_blocked(depth):
    view = envelope()
    tau = tuple(depth if abs(math.remainder(bearing - math.pi, math.tau)) < math.pi / 2 else value
                for bearing, value in zip(view.bearings, view.tau, strict=True))
    return replace(view, tau=tau)


def _in_box(pose, point, heading):
    return (math.hypot(pose[0] - point[0], pose[1] - point[1]) <= BOX.position
            and abs(math.remainder(pose[2] - heading, math.tau)) <= BOX.heading)


class TerminalCaptureTests(unittest.TestCase):
    def test_reverse_capture_ends_and_brakes_inside_the_box(self):
        point, heading = (-0.3, 0.0), 0.0
        capture = terminal_capture(_sampled(envelope()), point, heading, direction=-1, box=BOX,
                                   lag_travel=0.04, reverse_weight=DOCKING.reverse_weight,
                                   radius=KINEMATICS.turn_radius)
        self.assertIsNotNone(capture)
        self.assertEqual(capture.arc.direction, -1)
        self.assertEqual(capture.kind, "capture")
        self.assertTrue(_in_box(capture.end, point, heading))
        brake = pose_on_arc(capture.arc.curvature, -capture.remaining)
        self.assertTrue(_in_box(brake, point, heading))
        self.assertAlmostEqual(capture.remaining, capture.travel - 0.04)
        self.assertLessEqual(capture.travel, capture.arc.travel + 1e-9)

    def test_no_capture_when_clearance_stops_short_of_the_box(self):
        sampled = _sampled(_rear_blocked(0.1))
        self.assertIsNone(terminal_capture(sampled, (-0.3, 0.0), 0.0, direction=-1, box=BOX, lag_travel=0.04,
                                           reverse_weight=DOCKING.reverse_weight, radius=KINEMATICS.turn_radius))

    def test_no_capture_in_the_other_direction_or_outside_the_heading_box(self):
        sampled = _sampled(envelope())
        kwargs = dict(box=BOX, lag_travel=0.04, reverse_weight=DOCKING.reverse_weight, radius=KINEMATICS.turn_radius)
        self.assertIsNone(terminal_capture(sampled, (-0.3, 0.0), 0.0, direction=1, **kwargs))
        self.assertIsNone(terminal_capture(sampled, (-0.3, 0.0), 1.5, direction=-1, **kwargs))

    def test_nothing_is_planned_inside_the_box(self):
        sampled = _sampled(envelope())
        clearance = PolarClearance.from_envelope(envelope(), 2.0, 0.0)
        self.assertIsNone(terminal_leg(sampled, (0.05, 0.0), 0.0, committed=-1, box=BOX, lag_travel=0.04,
                                       clearance=clearance, radius=KINEMATICS.turn_radius, driving=DOCKING, moving=0))

    def test_setup_second_leg_ends_in_the_box_and_first_leg_stays_inside_the_limit(self):
        # Origin beside the body, facing across it: no single forward or reverse arc lands in the box.
        point, heading = (-0.1, 0.2), 0.0
        kwargs = dict(box=BOX, lag_travel=0.04, reverse_weight=DOCKING.reverse_weight, radius=KINEMATICS.turn_radius)
        for direction in (1, -1):
            self.assertIsNone(terminal_capture(_sampled(envelope()), point, heading, direction=direction, **kwargs))
        view = envelope()
        sampled = _sampled(view)
        clearance = PolarClearance.from_envelope(view, 2.0, 0.0)
        setup = outward_setup(sampled, point, heading, clearance=clearance, radius=KINEMATICS.turn_radius, box=BOX,
                              lag_travel=0.04, reverse_weight=DOCKING.reverse_weight, cusp=DOCKING.cusp, moving=0)
        self.assertIsNotNone(setup)
        self.assertEqual(setup.kind, "setup")
        self.assertIn(setup.then, (-1, 1))
        self.assertTrue(_in_box(setup.end, point, heading))
        start = pose_on_arc(setup.arc.curvature, setup.arc.direction * setup.travel)
        self.assertLessEqual(math.hypot(start[0] - point[0], start[1] - point[1]), BOX.limit)
        self.assertIn(round(setup.travel / STEP), (1, 3, 6))

    def test_held_setup_continues_its_arc_then_releases_at_its_length(self):
        point, heading = (-0.1, 0.2), 0.0
        sampled = _sampled(envelope())
        clearance = PolarClearance.from_envelope(envelope(), 2.0, 0.0)
        setup = outward_setup(sampled, point, heading, clearance=clearance, radius=KINEMATICS.turn_radius, box=BOX,
                              lag_travel=0.04, reverse_weight=DOCKING.reverse_weight, cusp=DOCKING.cusp, moving=0)
        check = dict(point=point, heading=heading, box=BOX, lag_travel=0.04,
                     clearance=clearance, radius=KINEMATICS.turn_radius)
        rest = held_setup(sampled, setup, progress=0.0, **check)
        self.assertEqual((rest.arc.curvature, rest.arc.direction), (setup.arc.curvature, setup.arc.direction))
        self.assertAlmostEqual(rest.travel, setup.travel)
        self.assertTrue(_in_box(rest.end, point, heading))
        self.assertEqual(rest.then, setup.then)
        self.assertIsNone(held_setup(sampled, setup, progress=setup.travel, **check))
        self.assertIsNone(held_setup(sampled, setup, progress=0.0, **{**check, "point": (5.0, 5.0)}))

    def test_a_finished_setup_without_capture_releases_the_commit(self):
        # Heading 2 rad off the box: no capture or setup from here, so the committed leg decides.
        seam = contract(envelope=envelope(), origin_fix=fix())
        common = dict(eps=0.002, heading=2.0, reaction=0.1, box=BOX)
        held = dock_drive(seam, (0.0, 0.3), DOCKING, committed=1, dwell_complete=True, **common)
        self.assertIsNone(held.leg)
        self.assertEqual(held.direction, 1)
        free = dock_drive(seam, (0.0, 0.3), DOCKING, committed=0, dwell_complete=False, **common)
        arc = next(arc for arc in _sampled(envelope()) if arc.direction == 1)
        for then in (-1, 1):
            with self.subTest(then=then):
                done = Capture(arc, STEP, STEP, (0.0, 0.3, 2.0), "setup", then)
                released = dock_drive(seam, (0.0, 0.3), DOCKING, committed=1, dwell_complete=True,
                                      held=done, progress=STEP, **common)
                self.assertIsNone(released.leg)
                # Neither leg's direction is held: the choice is the uncommitted one.
                self.assertEqual((released.direction, released.command), (free.direction, free.command))

    def test_dock_drive_without_a_terminal_leg_is_unchanged(self):
        seam = contract(envelope=_rear_blocked(0.1), origin_fix=fix())
        kwargs = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=True, reaction=0.1)
        plain = dock_drive(seam, (-0.7, 0.0), DOCKING, **kwargs)
        boxed = dock_drive(seam, (-0.7, 0.0), DOCKING, box=BOX, **kwargs)
        self.assertIsNone(boxed.leg)
        self.assertEqual((plain.command, plain.direction), (boxed.command, boxed.direction))

    def test_homing_drives_the_capture_in_its_committed_direction_and_records_the_leg(self):
        plugin = Homing()
        shared = {DOCK_KEY: DockCommit(direction=-1, tick=0)}
        active = mission("dock", "homing", target=None)
        candidate = plugin.propose(context(shared, 1, contract(origin_fix=fix(0.3)), active=active))
        self.assertLess(candidate.command.throttle, 0.0)
        self.assertGreaterEqual(abs(candidate.command.throttle), min(DOCKING.min_throttle, 1.0))
        leg = shared[DOCK_KEY].leg
        self.assertIsNotNone(leg)
        self.assertEqual(leg.kind, "capture")
        self.assertEqual(shared[DOCK_KEY].direction, -1)


class LiveRevalidationTests(unittest.TestCase):
    def test_a_capture_reaches_the_box_only_where_its_end_and_braking_pose_are_boxed(self):
        point, heading = (-0.3, 0.0), 0.0
        capture = terminal_capture(_sampled(envelope()), point, heading, direction=-1, box=BOX,
                                   lag_travel=0.04, reverse_weight=DOCKING.reverse_weight,
                                   radius=KINEMATICS.turn_radius)
        clearance = PolarClearance.from_envelope(envelope(), 2.0, 0.0)
        check = dict(box=BOX, lag_travel=0.04, clearance=clearance, radius=KINEMATICS.turn_radius)
        self.assertTrue(reaches_box(capture, point, heading, **check))
        self.assertFalse(reaches_box(capture, (-0.3 - 2 * BOX.position, 0.0), heading, **check))
        self.assertFalse(reaches_box(capture, point, heading + 2 * BOX.heading, **check))

    def test_a_setup_reaches_the_box_only_with_a_second_leg_from_its_first_leg_end(self):
        point, heading = (-0.1, 0.2), 0.0
        sampled = _sampled(envelope())
        clearance = PolarClearance.from_envelope(envelope(), 2.0, 0.0)
        setup = outward_setup(sampled, point, heading, clearance=clearance, radius=KINEMATICS.turn_radius, box=BOX,
                              lag_travel=0.04, reverse_weight=DOCKING.reverse_weight, cusp=DOCKING.cusp, moving=0)
        check = dict(box=BOX, lag_travel=0.04, clearance=clearance, radius=KINEMATICS.turn_radius)
        self.assertTrue(reaches_box(setup, point, heading, **check))
        self.assertFalse(reaches_box(setup, (5.0, 5.0), heading, **check))

    def test_dock_drive_keeps_a_carried_leg_valid_on_the_measurement_and_reseeds_one_that_is_not(self):
        seam = contract(envelope=envelope(), origin_fix=fix())
        common = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=False, reaction=0.1, box=BOX)
        carried = dock_drive(seam, (-0.3, 0.0), DOCKING, **common)
        self.assertEqual(carried.leg.kind, "capture")
        same = dock_drive(seam, (-0.3, 0.0), DOCKING, live=((-0.3, 0.0), 0.0), **common)
        self.assertFalse(same.reseed)
        self.assertEqual((same.command, same.leg), (carried.command, carried.leg))
        far = (-0.3 - 2 * BOX.position, 0.0)
        moved = dock_drive(seam, (-0.3, 0.0), DOCKING, live=(far, 0.0), **common)
        replanned = dock_drive(seam, far, DOCKING, **common)
        self.assertEqual(replanned.leg.arc.direction, carried.leg.arc.direction)
        self.assertTrue(moved.reseed)
        self.assertEqual(moved.command, replanned.command)
        self.assertNotEqual(moved.command, carried.command)

    def test_a_measurement_alone_does_not_reverse_the_leg_in_force(self):
        seam = contract(envelope=envelope(), origin_fix=fix())
        common = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=False, reaction=0.1, box=BOX)
        carried = dock_drive(seam, (-0.3, 0.0), DOCKING, **common)
        ahead = (0.3, 0.0)  # measured ahead: only a forward leg reaches the box there
        self.assertEqual(dock_drive(seam, ahead, DOCKING, **{**common, "committed": 1}).leg.arc.direction, 1)
        kept = dock_drive(seam, (-0.3, 0.0), DOCKING, live=(ahead, 0.0), **common)
        self.assertFalse(kept.reseed)
        self.assertEqual((kept.command, kept.leg), (carried.command, carried.leg))


class FallbackRetentionTests(unittest.TestCase):
    def test_the_applied_path_is_the_hold_up_to_half_a_turn_radius_then_the_reaction_travel(self):
        self.assertAlmostEqual(_applied_path(0.2, 1.0, 0.1, 0.5), 0.2 + 0.02)
        self.assertAlmostEqual(_applied_path(-0.4, 1.0, 0.1, 0.5), 0.25 + 0.04)
        self.assertAlmostEqual(_applied_path(0.4, 0.0, 0.1, 0.5), 0.04)

    def test_a_fallback_not_clear_for_its_applied_path_is_not_committed(self):
        clearance = PolarClearance.from_envelope(envelope(), 2.0, 0.0)
        kwargs = dict(clearance=clearance, turn_back=-1, radius=KINEMATICS.turn_radius, lag_travel=0.04)
        arc = Arc(0.0, 1, 0.1, pose_on_arc(0.0, 0.1))
        self.assertFalse(_fallback_commits(arc, ((-0.7, 0.0), 0.0), BOX, path=0.2, **kwargs))
        self.assertTrue(_fallback_commits(replace(arc, travel=0.2), ((-0.7, 0.0), 0.0), BOX, path=0.2, **kwargs))

    def test_a_fallback_that_leaves_the_dock_limit_hands_back_to_homing(self):
        clearance = PolarClearance.from_envelope(_rear_blocked(0.0), 2.0, 0.0)
        arc = Arc(0.0, 1, 0.9, pose_on_arc(0.0, 0.9))
        kwargs = dict(clearance=clearance, turn_back=-1, radius=KINEMATICS.turn_radius, lag_travel=0.04)
        self.assertTrue(_fallback_commits(arc, ((-0.7, 0.0), 0.0), BOX, path=0.2, **kwargs))

    def test_a_fallback_inside_the_limit_is_committed_only_with_a_turn_back_into_the_box(self):
        arc = Arc(0.0, 1, 0.9, pose_on_arc(0.0, 0.9))
        goal = ((-0.17, 0.0), 0.0)
        for view, expected in ((envelope(), True), (_rear_blocked(0.0), False)):
            with self.subTest(expected=expected):
                clearance = PolarClearance.from_envelope(view, 2.0, 0.0)
                self.assertEqual(_fallback_commits(arc, goal, BOX, path=0.1, clearance=clearance, turn_back=-1,
                                                   radius=KINEMATICS.turn_radius, lag_travel=0.04), expected)

    def test_a_blocked_committed_direction_re_plans_a_fallback_that_only_carries_the_body_away(self):
        seam = contract(envelope=_rear_blocked(0.0), origin_fix=fix())
        kwargs = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=True, reaction=0.1, box=BOX)
        near = dock_drive(seam, (-0.2, 0.0), DOCKING, **kwargs)
        self.assertGreater(near.command.throttle, 0.0)
        self.assertEqual(near.direction, 0)
        # From the edge of the limit the same fallback leaves it: homing approaches again.
        edge = dock_drive(seam, (-BOX.limit + 0.01, 0.0), DOCKING, **kwargs)
        self.assertGreater(edge.command.throttle, 0.0)
        self.assertEqual(edge.direction, 1)

if __name__ == "__main__":
    unittest.main()
