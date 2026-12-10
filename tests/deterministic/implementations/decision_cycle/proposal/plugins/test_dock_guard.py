"""T4' dock hysteresis, graph-stop bound, and leg commitment.

The bound's numbers are locked to the registration gate, the odometry model,
and the strict stop grade. ``ODOM_BOUND_SCALE`` is the contract's factor of
two on that 1-sigma model. ``motion.integrate`` does not name it: it stores
variance as std squared and adds the 1-sigma terms once per decision.
"""

from dataclasses import replace
import inspect
import unittest

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import (
    CAPTURE_RADIUS, DOCK_BOX, ORIGIN_FIX_CARRY, SLACK_RETURN,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import (
    ODOMETRY_HEADING_DRIFT,
    ODOMETRY_HEADING_FLOOR,
    ODOMETRY_TRANSLATION_DRIFT,
    ODOMETRY_TRANSLATION_FLOOR,
    integrate,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.registration import MATCH_DISTANCE
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.homing.plugin import DOCK_KEY, DockCommit, Homing
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, PhaseState
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY, MissionFsm
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    MIN_TRAVEL,
    Arc,
    Driving,
    _choose_arc,
    body_point,
    commit_dwell_ticks,
    committed_dock_arc,
    dock_body_goal,
    dock_throttle,
    drive_toward,
    to_go,
    moving_direction,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.graph_guard import (
    GRADE_HEADING,
    GRADE_POSITION,
    ODOM_BOUND_SCALE,
    ODOM_HDG_DRIFT,
    ODOM_HDG_FLOOR,
    ODOM_POS_DRIFT,
    ODOM_POS_FLOOR,
    RAY_HEADING_GATE,
    RAY_POSITION_GATE,
    GraphAnchor,
    Pose2,
    accumulate_graph,
    consider,
    graph_bound,
    headroom_ok,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import DOCK_RADIUS, FIX_MAX_AGE
from scripts.spatial_benchmark.evaluation import CRITERIA, SLACK
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, mission


def _leg_kwargs(driving: Driving) -> dict:
    return dict(
        radius=0.5, min_travel=MIN_TRAVEL, reverse_weight=driving.reverse_weight, moving=0,
        cusp=driving.cusp, clearance=None, position_tolerance=driving.position_tolerance,
        heading_tolerance=driving.heading_tolerance,
    )


class ConstantLockTests(unittest.TestCase):
    def test_bound_constants_match_registration_odometry_and_the_grade(self):
        self.assertEqual(MATCH_DISTANCE, 0.12)
        self.assertEqual(CAPTURE_RADIUS, 1.0)
        self.assertEqual(RAY_POSITION_GATE, MATCH_DISTANCE)
        self.assertEqual(RAY_HEADING_GATE, MATCH_DISTANCE / CAPTURE_RADIUS)
        self.assertEqual(ODOM_POS_FLOOR, ODOMETRY_TRANSLATION_FLOOR)
        self.assertEqual(ODOM_POS_DRIFT, ODOMETRY_TRANSLATION_DRIFT)
        self.assertEqual(ODOM_HDG_FLOOR, ODOMETRY_HEADING_FLOOR)
        self.assertEqual(ODOM_HDG_DRIFT, ODOMETRY_HEADING_DRIFT)
        self.assertEqual((GRADE_POSITION, GRADE_HEADING), (CRITERIA.position, CRITERIA.heading))
        self.assertEqual((CRITERIA.position, CRITERIA.heading), (0.34, 0.5))
        # The factor of two is the contract's width on the published 1-sigma model, not a motion.py literal.
        self.assertEqual(ODOM_BOUND_SCALE, 2.0)
        source = inspect.getsource(integrate)
        self.assertIn("translation ** 2", source)
        self.assertIn("angle ** 2", source)
        self.assertNotIn("ODOM_BOUND_SCALE", source)

    def test_origin_fix_constants_match_the_dock_box_the_slack_return_and_the_fix_age(self):
        config = MissionConfig()
        self.assertEqual(DOCK_BOX, (config.dock_position, config.dock_heading))
        self.assertEqual(SLACK_RETURN, (SLACK.position, SLACK.heading))
        self.assertEqual(ORIGIN_FIX_CARRY, FIX_MAX_AGE)
        self.assertEqual(config.fix_max_age, FIX_MAX_AGE)

    def test_low_motion_passes_and_excess_length_turn_or_residual_refuses(self):
        low_pos, low_hdg = graph_bound(delta_pos=0.0, delta_hdg=0.0, k=1, length=0.0, turn=0.0, slip=0.0)
        self.assertAlmostEqual(low_hdg, 0.122)
        self.assertAlmostEqual(low_pos, 0.121)
        self.assertTrue(headroom_ok(0.15, 0.35, low_pos, low_hdg))
        wide_pos, _ = graph_bound(delta_pos=0.25, delta_hdg=0.0, k=1, length=0.0, turn=0.0, slip=0.0)
        self.assertGreaterEqual(wide_pos, 0.37)
        self.assertFalse(headroom_ok(0.15, 0.0, wide_pos, low_hdg))
        _, turned = graph_bound(delta_pos=0.0, delta_hdg=0.0, k=1, length=0.0, turn=1.0, slip=0.0)
        self.assertAlmostEqual(turned, 0.182)
        self.assertFalse(headroom_ok(0.0, 0.35, low_pos, turned))
        travelled, _ = graph_bound(delta_pos=0.0, delta_hdg=0.0, k=1, length=1.0, turn=0.0, slip=0.0)
        self.assertFalse(headroom_ok(0.15, 0.0, travelled, low_hdg))


class GraphStopTests(unittest.TestCase):
    def setUp(self):
        self.shared = {}
        self.plugin = MissionFsm()

    def decide(self, tick, seam):
        FILTER.write(self.shared, FilterOutcome(tick - 1, "feasible", None, None, "test plan"))
        self.plugin.propose(context(self.shared, tick, seam))
        return self.shared[STATE_KEY]

    def test_anchored_graph_pose_stops_only_with_headroom(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        ray = fix(0.40)
        envelope = replace(ray, source="graph")
        opened = self.decide(1, contract(origin_fix=ray, envelope_pose=envelope, timestamp_ms=1000))
        self.assertEqual(opened.phase, "dock")
        self.assertIsNotNone(opened.guard)
        self.assertEqual(opened.guard.k, 0)

        moved = replace(fix(0.05), source="graph")
        stopped = self.decide(2, contract(
            origin_fix=moved, envelope_pose=replace(moved, age=0), timestamp_ms=2000,
        ))
        self.assertEqual(stopped.phase, "stop")
        self.assertIsNotNone(stopped.guard_view)
        self.assertTrue(stopped.guard_view.stopped)
        self.assertTrue(stopped.guard_view.guard_pass)
        self.assertEqual(stopped.guard_view.basis, "graph")
        self.assertAlmostEqual(stopped.guard_view.length, 0.35)
        self.assertLessEqual(stopped.guard_view.d + stopped.guard_view.b_pos, GRADE_POSITION)

    def test_ray_carried_pose_can_stop_when_the_graph_pose_refuses(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        ray = fix(0.1604, -0.0336, -0.2437)
        envelope = replace(fix(0.1416, -0.132, -0.209), source="graph")
        self.decide(1, contract(origin_fix=ray, envelope_pose=envelope, timestamp_ms=1000))
        graph = replace(fix(0.1087, -0.1251, -0.206), source="graph")
        stopped = self.decide(2, contract(origin_fix=graph, envelope_pose=graph, timestamp_ms=2000))
        self.assertEqual(stopped.phase, "stop")
        view = stopped.guard_view
        self.assertFalse(view.guard_pass)
        self.assertTrue(view.pass_c)
        self.assertEqual(view.basis, "carried")
        self.assertEqual(view.as_trace()["basis"], "carried")
        self.assertAlmostEqual(view.cx, 0.1275)
        self.assertAlmostEqual(view.cz, -0.0267)
        self.assertAlmostEqual(view.ch, -0.2407)
        self.assertAlmostEqual(view.b_pos_c, view.b_pos - view.delta_pos)

    def test_graph_can_stop_when_the_carried_pose_is_outside_the_box(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        envelope = replace(fix(0.24), source="graph")
        self.decide(1, contract(origin_fix=fix(0.30), envelope_pose=envelope, timestamp_ms=1000))
        graph = replace(fix(0.10), source="graph")
        stopped = self.decide(2, contract(origin_fix=graph, envelope_pose=graph, timestamp_ms=2000))
        self.assertEqual(stopped.phase, "stop")
        self.assertEqual(stopped.guard_view.basis, "graph")
        self.assertGreater(stopped.guard_view.d_c, self.plugin.config.dock_position)

    def test_missing_envelope_leaves_only_the_graph_basis(self):
        for present_at_start, present_at_stop in ((False, True), (True, False)):
            with self.subTest(anchor=present_at_start, current=present_at_stop):
                self.shared[STATE_KEY] = PhaseState(phase="dock")
                ray = fix(0.17)
                graph = replace(fix(0.05), source="graph")
                self.decide(1, contract(origin_fix=ray, envelope_pose=ray if present_at_start else None))
                stopped = self.decide(2, contract(origin_fix=graph, envelope_pose=graph if present_at_stop else None))
                self.assertEqual(stopped.phase, "stop")
                view = stopped.guard_view.as_trace()
                self.assertEqual(view["basis"], "graph")
                self.assertFalse(view["pass_c"])
                for field in ("cx", "cz", "ch", "d_c", "abs_h_c", "B_pos_c"):
                    self.assertIsNone(view[field])

    def test_co_biased_graph_and_envelope_give_the_same_headroom_decision(self):
        ray = Pose2(-0.10, 0.0, 0.0)
        anchor = GraphAnchor(ray=ray, envelope0=ray, k=10, length=0.8, turn=0.6, previous=ray)
        graph = Pose2(ray.x + 0.214, 0.0, ray.h + 0.212)
        view = consider(accumulate_graph(anchor, graph), graph, graph, 0.0)
        self.assertAlmostEqual(view.d, view.d_c)
        self.assertAlmostEqual(view.abs_h, view.abs_h_c)
        self.assertAlmostEqual(view.b_pos, view.b_pos_c)
        self.assertFalse(view.guard_pass)
        self.assertEqual(view.guard_pass, view.pass_c)

    def test_graph_pose_that_disagrees_with_the_envelope_does_not_stop(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        ray = fix(0.40)
        self.decide(1, contract(origin_fix=ray, envelope_pose=replace(ray, source="graph"), timestamp_ms=1000))
        jumped = replace(fix(0.05), source="graph")
        held = self.decide(2, contract(
            origin_fix=jumped, envelope_pose=replace(ray, source="graph"), timestamp_ms=2000,
        ))
        self.assertEqual(held.phase, "dock")
        self.assertFalse(held.guard_view.guard_pass)
        self.assertGreater(held.guard_view.delta_pos, 0.30)
        self.assertFalse(held.guard_view.stopped)

    def test_graph_stop_requires_an_anchor_from_this_visit(self):
        boxed = replace(fix(), source="graph")
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        stayed = self.decide(1, contract(origin_fix=boxed, envelope_pose=boxed))
        self.assertEqual(stayed.phase, "dock")
        self.assertIsNone(stayed.guard)

    def test_a_carried_registration_stops_in_the_box_until_it_ages_out(self):
        for age, source, expected in ((ORIGIN_FIX_CARRY, "ray_registration", "stop"),
                                      (ORIGIN_FIX_CARRY + 1, "graph", "dock")):
            with self.subTest(age=age):
                self.shared = {STATE_KEY: PhaseState(phase="dock")}
                carried = replace(fix(0.05), source=source, age=age)
                self.assertEqual(self.decide(1, contract(origin_fix=carried, envelope_pose=carried)).phase, expected)

    def test_fresh_ray_outside_the_dock_radius_does_not_arm_the_guard(self):
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        opened = self.decide(1, contract(origin_fix=fix(0.70)))
        self.assertEqual(opened.phase, "dock")
        self.assertIsNone(opened.guard)
        graph = replace(fix(0.05), source="graph")
        stayed = self.decide(2, contract(origin_fix=graph, envelope_pose=graph))
        self.assertEqual(stayed.phase, "dock")

    def test_hysteresis_holds_at_the_sum_of_the_radii(self):
        limit = DOCK_RADIUS + 0.15
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        edge = replace(fix(limit), source="graph", age=10)
        self.assertEqual(self.decide(1, contract(origin_fix=edge)).phase, "dock")
        self.shared[STATE_KEY] = PhaseState(phase="dock")
        beyond = replace(fix(limit + 0.05), source="graph", age=1)
        self.assertEqual(self.decide(2, contract(origin_fix=beyond)).phase, "home")

    def test_biased_graph_pose_inside_the_stop_box_is_refused(self):
        """Offset only the graph pose by the plan's 0.214τ / 0.212 rad stress.

        x=-0.10 with a zero residual stays inside the stop box after that offset
        and must still fail the grade headroom. The bound is not widened to force this.
        """
        ray = Pose2(-0.10, 0.0, 0.0)
        anchor = GraphAnchor(ray=ray, envelope0=ray, k=0, length=0.0, turn=0.0, previous=ray)
        graph = Pose2(-0.10 + 0.214, 0.0, 0.212)
        view = consider(anchor, graph, ray, 0.0)
        self.assertLessEqual(view.d, 0.15)
        self.assertLessEqual(view.abs_h, 0.35)
        self.assertGreaterEqual(view.b_pos + 1e-12, 0.334)
        self.assertGreaterEqual(view.b_hdg + 1e-12, 0.332)
        self.assertFalse(view.guard_pass)
        self.assertGreater(view.d + view.b_pos, GRADE_POSITION)
        self.assertGreater(view.abs_h + view.b_hdg, GRADE_HEADING)


class CommitmentTests(unittest.TestCase):
    def test_a_blocked_leg_releases_before_dwell_and_a_live_leg_waits(self):
        driving = Driving(position_tolerance=0.14, heading_tolerance=0.35)
        only_reverse = [Arc(0.0, -1, 0.4, (-0.4, 0.0, 0.0))]
        _, released = committed_dock_arc(
            only_reverse, (-0.3, 0.0), 0.0, radius=0.5, driving=driving, clearance=None,
            committed=1, dwell_complete=False,
        )
        self.assertEqual(released, -1)
        both = [Arc(0.0, 1, 1.0, (1.0, 0.0, 0.0)), Arc(0.0, -1, 1.0, (-1.0, 0.0, 0.0))]
        _, held = committed_dock_arc(
            both, (0.8, 0.0), 0.0, radius=0.5, driving=driving, clearance=None,
            committed=-1, dwell_complete=False,
        )
        self.assertEqual(held, -1)

    def test_release_after_dwell_requires_two_cusps(self):
        driving = Driving(position_tolerance=0.14, heading_tolerance=0.35, cusp=0.18)
        candidates = [
            Arc(0.0, 1, 1.0, (1.0, 0.0, 0.0)),
            Arc(0.0, -1, 1.0, (-1.0, 0.0, 0.0)),
            Arc(2.0, 1, 0.8, (0.3, 0.4, 0.8)),
            Arc(-2.0, -1, 0.8, (-0.3, -0.4, -0.8)),
        ]
        kwargs = _leg_kwargs(driving)
        saw_release, saw_hold = False, False
        for point in ((0.8, 0.0), (-0.8, 0.0), (0.2, 0.15), (-0.15, 0.2)):
            for committed in (1, -1):
                held = [arc for arc in candidates if arc.direction == committed]
                opposite = [arc for arc in candidates if arc.direction == -committed]
                held_cost = _choose_arc(held, point, 0.0, **kwargs)[0]
                opposite_cost = _choose_arc(opposite, point, 0.0, **kwargs)[0]
                _, direction = committed_dock_arc(
                    candidates, point, 0.0, radius=0.5, driving=driving, clearance=None,
                    committed=committed, dwell_complete=True,
                )
                if opposite_cost + 2 * driving.cusp < held_cost:
                    self.assertEqual(direction, -committed)
                    saw_release = True
                else:
                    self.assertEqual(direction, committed)
                    saw_hold = True
        self.assertTrue(saw_release)
        self.assertTrue(saw_hold)

    def test_goal_jitter_of_six_hundredths_does_not_flip_a_committed_leg(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        opened = plugin.propose(context({}, 1, contract(origin_fix=fix(0.40)), active=active))
        self.assertLess(opened.command.throttle, 0.0)
        for dx in (-0.06, 0.0, 0.06):
            shared = {DOCK_KEY: DockCommit(direction=-1, tick=10, travel=0.0, x=0.40, z=0.0)}
            candidate = plugin.propose(context(shared, 11, contract(origin_fix=fix(0.40 + dx)), active=active))
            self.assertIsNotNone(candidate.command)
            self.assertLess(candidate.command.throttle, 0.0)
            self.assertEqual(shared[DOCK_KEY].direction, -1)

    def test_held_dock_command_follows_odometry_through_registration_jitter(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        held = DockCommit(direction=-1, tick=10, x=0.40, z=0.0, ox=0.0, oz=0.0, oh=0.0)
        env = replace(fix(0.35, 0.01, 0.02), source="graph")
        commands = []
        for jitter in (-0.06, 0, 0.06):
            shared = {DOCK_KEY: held}
            measurement = fix(env.x + jitter, env.z, env.heading + jitter)
            commands.append(plugin.propose(context(shared, 11, contract(
                origin_fix=measurement, envelope_pose=env,
            ), active=active)).command)
            self.assertEqual((shared[DOCK_KEY].ox, shared[DOCK_KEY].oz, shared[DOCK_KEY].oh), (0.0, 0.0, 0.0))
        direct = plugin.propose(context({DOCK_KEY: held}, 11, contract(origin_fix=env), active=active))
        self.assertIsNotNone(direct.command)
        self.assertEqual(commands, [direct.command] * len(commands))

    def test_inconsistent_registration_replaces_the_dock_reference(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        held = DockCommit(direction=-1, tick=10, x=0.34, z=0.0, ox=0.0, oz=0.0, oh=0.0)
        shared = {DOCK_KEY: held}
        env = replace(fix(0.34), source="graph")
        offset = 2 * RAY_POSITION_GATE + 0.01
        plugin.propose(context(shared, 11, contract(
            origin_fix=fix(env.x + offset), envelope_pose=env,
        ), active=active))
        self.assertEqual(shared[DOCK_KEY].direction, -1)
        self.assertAlmostEqual(shared[DOCK_KEY].ox, offset)

    def test_direction_change_clears_the_dock_reference(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        held = DockCommit(direction=-1, tick=10, x=0.40, z=0.0, ox=0.0, oz=0.0, oh=0.0)
        shared = {DOCK_KEY: held}
        ray = fix(0.40)
        plugin.propose(context(shared, 11, contract(
            origin_fix=ray, envelope_pose=ray, envelope=envelope(0.0),
        ), active=active))
        self.assertEqual(shared[DOCK_KEY].direction, 0)
        self.assertEqual((shared[DOCK_KEY].ox, shared[DOCK_KEY].oz, shared[DOCK_KEY].oh), (None, None, None))

    def test_missing_envelope_uses_the_current_dock_measurement(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        held = DockCommit(direction=-1, tick=10, x=0.40, z=0.0)
        seam = contract(origin_fix=fix(0.40, 0.10, 0.20))
        baseline = plugin.propose(context({DOCK_KEY: held}, 11, seam, active=active))
        shared = {DOCK_KEY: replace(held, ox=0.10, oz=-0.14, oh=0.20)}
        candidate = plugin.propose(context(shared, 11, seam, active=active))
        self.assertIsNotNone(baseline.command)
        self.assertEqual(candidate.command, baseline.command)

    def test_dwell_uses_measured_dt_and_is_at_least_two_ticks(self):
        self.assertEqual(commit_dwell_ticks(0.4, 0.0), 2)
        self.assertGreaterEqual(commit_dwell_ticks(0.4, 5.0 / 60.0), 2)


class DockCommandTests(unittest.TestCase):
    def test_dock_throttle_is_positive_off_the_goal_and_zero_at_it(self):
        # The dropped 0.02 floor is not reintroduced. A short remaining path stays positive.
        near = dock_throttle(0.4, 0.5, 0.01, 0.1)
        self.assertAlmostEqual(near, min(0.4, max(0.0, 0.4 * 0.01 / 0.5), 0.01 / 0.1))
        self.assertGreater(near, 0.0)
        self.assertLess(near, 0.02)
        self.assertEqual(dock_throttle(0.4, 0.5, 0.0, 0.1), 0.0)
        self.assertAlmostEqual(dock_throttle(0.4, 0.5, 2.0, 0.2), 0.4)
        radius = 0.5
        self.assertEqual(to_go((0.0, 0.0, 0.0), (0.0, 0.0), 0.0, radius, 1.5), 0.0)
        for point, heading in (((0.01, 0.0), 0.0), ((0.0, 0.01), 0.0), ((0.0, 0.0), 0.01), ((0.05, -0.02), 0.2)):
            remaining = to_go((0.0, 0.0, 0.0), point, heading, radius, 1.5)
            self.assertGreater(remaining, 0.0)
            self.assertGreater(dock_throttle(0.4, 0.5, remaining, 0.12), 0.0)

    def test_homing_dock_is_positive_off_the_exact_goal_and_stop_is_zero(self):
        plugin = Homing()
        active = mission("dock", "homing", target=None)
        at_goal = plugin.propose(context({}, 1, contract(origin_fix=fix(0.0, 0.0, 0.0)), active=active))
        self.assertIsNotNone(at_goal.command)
        self.assertEqual(at_goal.command.throttle, 0.0)
        for pose in (fix(0.05), fix(0.0, 0.0, 0.2), fix(0.02, -0.01, 0.05)):
            command = plugin.propose(context({}, 1, contract(origin_fix=pose), active=active)).command
            self.assertIsNotNone(command)
            self.assertGreater(abs(command.throttle), 0.0)
        stopped = plugin.propose(context({}, 2, contract(origin_fix=fix(0.2)), active=mission("stop", "homing", target=None)))
        self.assertEqual(stopped.command.throttle, 0.0)

    def test_dock_body_goal_rotates_by_the_envelope_heading(self):
        measurement = fix(0.3, 0.1, heading=0.4)
        self.assertEqual(dock_body_goal(measurement, None), body_point(measurement, 0.0, 0.0))
        goal = dock_body_goal(measurement, 1.2)
        rotated = body_point(replace(measurement, heading=1.2), 0.0, 0.0)
        self.assertEqual(goal, rotated)
        self.assertNotEqual(goal, body_point(measurement, 0.0, 0.0))

    def test_home_command_matches_drive_toward(self):
        plugin = Homing()
        seam = contract(origin_fix=fix(1.2))
        active = mission("home", "homing", target=None)
        shared = {}
        candidate = plugin.propose(context(shared, 1, seam, active=active))
        expected = drive_toward(
            seam, (0.0, 0.0), plugin.driving, eps=active.eps, heading=None, moving=moving_direction(shared),
        )
        self.assertEqual(candidate.command, expected)
