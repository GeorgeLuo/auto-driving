"""Terminal dock capture: a committed-direction leg that ends and brakes in the stop box."""

from dataclasses import replace
import math
import unittest

from autonomy.decision_cycle.action.publication import CONTROL_APPLICATIONS_KEY
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.proposal.plugins.homing.ledger import prior_application
from implementations.decision_cycle.proposal.plugins.homing.plugin import DOCK_KEY, DockCommit, Homing
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    STEP,
    Arc,
    Capture,
    PolarClearance,
    StopBox,
    ZERO_PARALLAX_CAP,
    _terminal_throttle,
    _turns_back_inside,
    arcs,
    dock_throttle,
    drives_leg,
    dock_drive,
    held_setup,
    outward_setup,
    pose_on_arc,
    reaches_box,
    steering_for_curvature,
    terminal_capture,
    terminal_leg,
)
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import staged, contract, context, envelope, fix, mission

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
        leg = staged(shared).leg
        self.assertIsNotNone(leg)
        self.assertEqual(leg.kind, "capture")
        self.assertEqual(staged(shared).direction, -1)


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
        self.assertEqual((moved.command, moved.leg), (replanned.command, replanned.leg))
        self.assertNotEqual(moved.leg, carried.leg)

    def test_a_measurement_alone_does_not_reverse_the_leg_in_force(self):
        seam = contract(envelope=envelope(), origin_fix=fix())
        common = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=False, reaction=0.1, box=BOX)
        self.assertEqual(dock_drive(seam, (-0.3, 0.0), DOCKING, **common).leg.arc.direction, -1)
        ahead = (0.3, 0.0)  # measured ahead: only a forward leg reaches the box there
        self.assertEqual(dock_drive(seam, ahead, DOCKING, **{**common, "committed": 1}).leg.arc.direction, 1)
        released = dock_drive(seam, (-0.3, 0.0), DOCKING, live=(ahead, 0.0), **common)
        # The carried leg misses the box on the measurement and no backward leg reaches it there:
        # it is released, not driven, and the carried reference is not reseeded.
        self.assertFalse(released.reseed)
        self.assertIsNone(released.leg)
        self.assertNotEqual(released.direction, 1)

    def test_an_empty_search_on_the_measurement_releases_the_leg_without_reseeding(self):
        seam = contract(envelope=envelope(), origin_fix=fix())
        common = dict(eps=0.002, heading=0.0, committed=-1, dwell_complete=False, reaction=0.1, box=BOX)
        self.assertEqual(dock_drive(seam, (-0.3, 0.0), DOCKING, **common).leg.kind, "capture")
        lost = (5.0, 5.0)  # beyond the dock limit: no terminal leg is planned there
        self.assertIsNone(dock_drive(seam, lost, DOCKING, **common).leg)
        released = dock_drive(seam, (-0.3, 0.0), DOCKING, live=(lost, 0.0), **common)
        self.assertFalse(released.reseed)
        self.assertIsNone(released.leg)
        # The fallback is ranked on the measurement, as a drive planned there without a box.
        fallback = dock_drive(seam, lost, DOCKING, **{**common, "box": None})
        self.assertEqual(released.command, fallback.command)


class FallbackRetentionTests(unittest.TestCase):
    def test_a_fallback_that_stays_inside_the_dock_limit_is_retained(self):
        point = (-0.17, 0.0)  # origin behind, well inside the limit
        self.assertTrue(_turns_back_inside(Arc(0.0, 1, 0.9, pose_on_arc(0.0, 0.9)), point, BOX, 0.3))

    def test_a_fallback_that_leaves_the_dock_limit_within_its_reach_is_released(self):
        point = (-0.5, 0.0)
        self.assertFalse(_turns_back_inside(Arc(0.0, 1, 0.9, pose_on_arc(0.0, 0.9)), point, BOX, 0.4))

    def test_clearance_cut_travel_bounds_the_check(self):
        point = (-0.5, 0.0)
        self.assertTrue(_turns_back_inside(Arc(0.0, 1, 0.2, pose_on_arc(0.0, 0.2)), point, BOX, 0.4))

    def test_a_blocked_committed_direction_commits_a_fallback_that_brakes_inside_the_limit(self):
        seam = contract(envelope=_rear_blocked(0.0), origin_fix=fix())
        kwargs = dict(eps=0.002, heading=2.0, committed=-1, dwell_complete=True, reaction=0.1, box=BOX)
        near = dock_drive(seam, (-0.3, 0.2), DOCKING, **kwargs)
        self.assertGreater(near.command.throttle, 0.0)
        self.assertEqual(near.direction, 1)
        # At the limit, forward travel within the braking reach leaves it: the fallback is re-planned.
        edge = dock_drive(seam, (-BOX.limit + 0.01, 0.0), DOCKING, **kwargs)
        self.assertGreater(edge.command.throttle, 0.0)
        self.assertEqual(edge.direction, 0)


def _leg(kind, direction, remaining, travel=0.25, curvature=1.18):
    arc = Arc(curvature, direction, travel, pose_on_arc(curvature, direction * travel))
    return Capture(arc, travel, remaining, arc.end, kind, 0 if kind == "capture" else -direction)


class TerminalThrottleTests(unittest.TestCase):
    """Capture speed: cruise, reaction law and parallax cap; the floor never exceeds a cap."""

    open_view = envelope()

    def test_a_certified_capture_drops_the_ramp_on_both_signs(self):
        for direction in (1, -1):
            leg = _leg("capture", direction, 0.2101)
            ramped = max(dock_throttle(0.4, DOCKING.slow_within, 0.2101, 0.0997), DOCKING.min_throttle)
            speed = _terminal_throttle(leg, DOCKING, 0.0997, self.open_view, settled=True)
            self.assertAlmostEqual(ramped, 0.1681, places=4)
            self.assertAlmostEqual(speed, 0.4)  # cruise binds: the law is 2.1

    def test_the_reaction_law_binds_near_the_braking_point(self):
        for direction in (1, -1):
            speed = _terminal_throttle(_leg("capture", direction, 0.02), DOCKING, 0.1, self.open_view, settled=True)
            self.assertAlmostEqual(speed, 0.2)
            self.assertLessEqual(speed * 0.1, 0.02 + 1e-12)  # reaction travel ends at the braking point

    def test_the_floor_never_overrides_the_law_or_cruise(self):
        self.assertAlmostEqual(_terminal_throttle(_leg("capture", -1, 0.005), DOCKING, 0.1, self.open_view, settled=True), 0.05)
        self.assertEqual(_terminal_throttle(_leg("capture", 1, 0.0), DOCKING, 0.1, self.open_view, settled=True), 0.0)
        slow = replace(DOCKING, cruise=0.1, reverse_cruise=0.1)
        for kind in ("capture", "setup"):
            for settled in (True, False):
                self.assertLessEqual(_terminal_throttle(_leg(kind, 1, 0.3), slow, 0.1, self.open_view, settled=settled), 0.1)

    def test_a_setup_and_an_unmeasured_reaction_keep_the_ramp(self):
        setup = _terminal_throttle(_leg("setup", -1, 0.2101), DOCKING, 0.0997, self.open_view, settled=True)
        self.assertAlmostEqual(setup, 0.4 * 0.2101 / DOCKING.slow_within)
        unmeasured = _terminal_throttle(_leg("capture", -1, 0.2101), DOCKING, 0.0, self.open_view, settled=True)
        self.assertAlmostEqual(unmeasured, 0.4 * 0.2101 / DOCKING.slow_within)
        unsettled = _terminal_throttle(_leg("capture", -1, 0.2101), DOCKING, 0.0997, self.open_view)
        self.assertAlmostEqual(unsettled, 0.4 * 0.2101 / DOCKING.slow_within)

    def test_the_parallax_cap_still_applies_last(self):
        fast = replace(DOCKING, cruise=0.9, reverse_cruise=0.9)
        leg = _leg("capture", 1, 1.0, travel=1.0, curvature=0.0)
        flagged = replace(self.open_view, zero_parallax=(True,) * len(self.open_view.bearings))
        self.assertAlmostEqual(_terminal_throttle(leg, fast, 0.1, self.open_view, settled=True), 0.9)
        self.assertAlmostEqual(_terminal_throttle(leg, fast, 0.1, flagged, settled=True), ZERO_PARALLAX_CAP)

    def test_only_the_applied_command_on_the_legs_arc_settles_it(self):
        step = (KINEMATICS.yaw_rate_left + KINEMATICS.yaw_rate_right) / (DOCKING.count - 1)
        for direction in (1, -1):
            leg = _leg("capture", direction, 0.2, curvature=4 * step)
            own = steering_for_curvature(leg.arc.curvature, KINEMATICS)
            adjacent = steering_for_curvature(leg.arc.curvature + step, KINEMATICS)
            farther = steering_for_curvature(leg.arc.curvature + 2 * step, KINEMATICS)
            self.assertTrue(drives_leg(leg, (own, 0.15 * direction), KINEMATICS, DOCKING.count))
            self.assertTrue(drives_leg(leg, (adjacent, 0.4 * direction), KINEMATICS, DOCKING.count))
            self.assertFalse(drives_leg(leg, (farther, 0.4 * direction), KINEMATICS, DOCKING.count))
            self.assertFalse(drives_leg(leg, (own, -0.15 * direction), KINEMATICS, DOCKING.count))  # a cusp
            self.assertFalse(drives_leg(leg, (own, 0.0), KINEMATICS, DOCKING.count))
            self.assertFalse(drives_leg(leg, None, KINEMATICS, DOCKING.count))


def _applied(steering, throttle, *, plugin="homing", applied=True, mode="autonomy"):
    metadata = {"plugin_ids": [plugin], "proposal_ids": ["p"], "proposal_id": "p", "plugin_id": plugin}
    return ControlApplication("d", mode, applied, "applied", AutonomyControl(steering=steering, throttle=throttle,
                                                                           metadata=metadata))


class SettledCaptureTests(unittest.TestCase):
    """Homing reads the prior application through the ledger's reconciliation before dropping the ramp."""

    def _propose(self, applications):
        shared = {DOCK_KEY: DockCommit(direction=-1, tick=0)}
        if applications is not None:
            shared[CONTROL_APPLICATIONS_KEY] = tuple(applications)
        active = mission("dock", "homing", target=None)
        return Homing().propose(context(shared, 1, contract(origin_fix=fix(0.3)), active=active)).command, shared

    def test_a_capture_already_driven_drops_the_ramp_and_one_entered_across_a_cusp_keeps_it(self):
        first, shared = self._propose(None)
        self.assertEqual(staged(shared).leg.kind, "capture")
        settled, _ = self._propose([_applied(first.steering, first.throttle)])
        cusp, _ = self._propose([_applied(first.steering, -first.throttle)])
        other, _ = self._propose([_applied(first.steering, first.throttle, plugin="recovery")])
        unapplied, _ = self._propose([_applied(first.steering, first.throttle, applied=False)])
        self.assertLess(settled.throttle, first.throttle)  # reverse: faster is more negative
        self.assertEqual((cusp, other, unapplied), (first, first, first))

    def test_the_reconciliation_is_the_ledgers(self):
        context_of = lambda items: context({CONTROL_APPLICATIONS_KEY: tuple(items)}, 1, contract())
        self.assertEqual(prior_application(context_of([_applied(0.2, -0.3)])).motion, (0.2, -0.3))
        for item in (_applied(0.2, -0.3, plugin="recovery"), _applied(0.2, -0.3, applied=False),
                     _applied(0.2, -0.3, mode="manual")):
            self.assertIsNone(prior_application(context_of([item])).motion)


if __name__ == "__main__":
    unittest.main()
