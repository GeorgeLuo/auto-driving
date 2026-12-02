from dataclasses import replace
from math import pi, tan
import unittest

from autonomy.decision_cycle.context import DecisionFrameContext
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import CLEARANCE_SCALE
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission, RecoveryOutcome
from scripts.spatial_benchmark import geometry as g
from scripts.spatial_benchmark.oracle import OracleContacts, OracleSlam
from scripts.spatial_benchmark.run import build_cycle
from scripts.spatial_benchmark.simulator import SimPose
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


def inputs(tick=1, *, mission=None, recovery=None):
    return UnderstandingInputs(tick, tick * 100, None, None, None, mission, recovery)


def slam_update(slam, state=None, *, tick=1, mission=None, recovery=None):
    return slam.update(state, inputs(tick, mission=mission, recovery=recovery),
                       calibration=None, contacts=None, clearance=None)


class OracleTests(unittest.TestCase):
    def test_envelope_distinguishes_seen_box_from_unseen_clearance(self):
        trajectory = trajectory_with_box()
        slam = OracleSlam(trajectory)
        state, initial = slam_update(slam)
        forward = initial.envelope.bearings.index(0.0)
        rear = initial.envelope.bearings.index(-pi)
        self.assertEqual(initial.envelope.provenance[forward], "abstain")
        for frame in range(1, 7):
            trajectory.record(SimPose(frame, frame * 0.1, 0, 0), 1, 0)
        _, mapped = slam_update(slam, state, tick=2)
        self.assertEqual(mapped.envelope.provenance[forward], "parallax_verified")
        self.assertFalse(any(mapped.envelope.thin_hazard))
        self.assertEqual(mapped.envelope.provenance[rear], "abstain")
        self.assertLess(mapped.envelope.tau[forward], (1.45 - 0.6 - trajectory.scene.radius) / 2)
        self.assertAlmostEqual(mapped.origin_fix.x, 0.3)

    def test_distant_returns_do_not_support_floor_outside_the_occupied_footprint(self):
        slam = OracleSlam(trajectory_with_box())
        state, estimate = slam_update(slam)
        blind = slam.grid.cell(0.17, 0)
        self.assertEqual(state.observed[blind], g.UNKNOWN)
        self.assertFalse(state.footprint_clear[blind])
        self.assertTrue(state.footprint_clear[slam.grid.cell(0, 0)])
        self.assertTrue(estimate.needs)

    def test_unseen_obstacles_and_map_rectangle_do_not_change_the_estimate(self):
        trajectory = trajectory_with_box()
        scene = trajectory.scene
        unseen = replace(scene.boxes[0], x=-0.7)
        different = replace(trajectory, scene=replace(scene, columns=7, rows=5, boxes=(*scene.boxes, unseen)))
        _, expected = slam_update(OracleSlam(trajectory))
        _, actual = slam_update(OracleSlam(different))
        self.assertEqual(expected, actual)

    def test_frontier_counts_explicit_abandonments_once_and_retires_on_three(self):
        slam = OracleSlam(trajectory_with_box())
        state, estimate = slam_update(slam)
        first = next(f for f in estimate.graph.frontiers if f.status == "open")
        mission = Mission(1, "explore", "frontier_explorer", first.frontier_id, None, 0.02, 0.15)
        state, _ = slam_update(slam, state, tick=2, mission=mission)
        mission = replace(mission, frame_index=2, target=None)
        state, estimate = slam_update(slam, state, tick=3, mission=mission)
        self.assertEqual({f.failed_attempts for f in estimate.graph.frontiers}, {0})
        for failures, frame in enumerate((3, 5, 7), start=1):
            mission = replace(mission, frame_index=frame, target="next-frontier", abandoned=first.frontier_id)
            state, _ = slam_update(slam, state, tick=frame + 1, mission=mission)
            state, estimate = slam_update(slam, state, tick=frame + 2, mission=mission)
            by_id = {f.frontier_id: f for f in estimate.graph.frontiers}
            self.assertEqual(by_id[first.frontier_id].failed_attempts, failures)
            self.assertNotIn("next-frontier", state.failed)
            self.assertEqual(by_id[first.frontier_id].status, "unresolved" if failures == 3 else "open")

    def test_recovery_escalation_counts_once_and_carries_its_blacklist(self):
        slam = OracleSlam(trajectory_with_box())
        state, estimate = slam_update(slam)
        name = next(f.frontier_id for f in estimate.graph.frontiers if f.status == "open")
        outcome = RecoveryOutcome("episode-1", "escalated", "retrace", 4, name, 50)
        state, _ = slam_update(slam, state, tick=2, recovery=outcome)
        _, estimate = slam_update(slam, state, tick=3, recovery=outcome)
        frontier = next(f for f in estimate.graph.frontiers if f.frontier_id == name)
        self.assertEqual((frontier.failed_attempts, frontier.blacklist_until), (1, 50))

    def test_calibration_publishes_nonlinear_curve_and_exact_clearance_scale(self):
        trajectory = trajectory_with_box()
        scene = trajectory.scene
        shared = {}
        build_cycle(trajectory).run(DecisionFrameContext("d1", 1, 100, shared_memory=shared))
        value = SEAM.read(shared)
        curve = value.kinematics.steering_curve
        self.assertEqual(len(curve), 101)
        for index, steering in ((0, -1), (25, -0.5), (50, 0), (75, 0.5), (100, 1)):
            self.assertAlmostEqual(curve[index], -scene.full_speed * tan(steering * 0.6) / 0.4)
        self.assertAlmostEqual(value.kinematics.lag, 1 / scene.fps)
        self.assertEqual(CLEARANCE_SCALE.read(shared).quantile, 1)
        self.assertEqual(value.envelope.sigma_scale, 1)

    def test_contacts_count_runs_and_progress_detects_no_motion_under_command(self):
        trajectory = trajectory_with_box()
        monitor = OracleContacts(trajectory)
        state, _ = monitor.update(None, inputs(), calibration=None, slam=None)
        for frame in range(1, 13):
            trajectory.record(SimPose(frame, 0.1 * frame, 0, 0), 1, 0)
        state, free = monitor.update(state, inputs(2), calibration=None, slam=None)
        self.assertAlmostEqual(free.progress.commanded, 0.6)
        self.assertAlmostEqual(free.progress.achieved, 0.6)
        self.assertFalse(free.progress.stuck_suspected)
        for tick in range(3, 29):
            frame = len(trajectory.frames)
            trajectory.record(SimPose(frame, 1.2, 0, 0), 1, 0)
            state, blocked = monitor.update(state, inputs(tick), calibration=None, slam=None)
            if tick == 3:
                event, = blocked.events
                self.assertEqual(event.status, "confirmed")
                self.assertAlmostEqual(event.bearing, 0)
                self.assertAlmostEqual(event.severity, 1)
            else:
                self.assertEqual(blocked.events, ())
        self.assertTrue(blocked.progress.stuck_suspected)
        self.assertAlmostEqual(blocked.risk.contact_rate, 1 / 0.6)
