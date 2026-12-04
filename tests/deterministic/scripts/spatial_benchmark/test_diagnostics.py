"""Verify the diagnostic geometry and the oracle-driven replay assembly."""

import io
import json
import math
import unittest
from dataclasses import replace
from unittest.mock import patch

import numpy as np

from autonomy.decision_cycle.action.publication import write_host_inputs
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import KeyframeTopometricSlam
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import Pose
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope
from scripts.spatial_benchmark.evidence import EvidenceRecorder
from scripts.spatial_benchmark.handicapped import HANDICAPS, HandicappedOracleSlam
from scripts.spatial_benchmark.oracle import OracleSlam
from scripts.spatial_benchmark.replay import ReplaySlam, compare_envelopes
from scripts.spatial_benchmark.run import build_cycle, decision_sensor_frame, require_no_plugin_error
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.streaks import CAUSES, Acquisition, _occlusion_causes, wall_ranges
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


class DiagnosticTests(unittest.TestCase):
    def test_wall_range_uses_first_physical_face_in_place_zero_units(self):
        trajectory = trajectory_with_box()
        ranges = wall_ranges(trajectory, Pose(0.25, 0, 0), np.array([0, math.pi / 2, math.pi]))
        self.assertAlmostEqual(ranges[0], (1.45 - 0.5) / trajectory.scene.full_speed)
        self.assertTrue(np.isinf(ranges[1:]).all())

    def test_streak_diagnostic_distinguishes_range_pose_and_reprojection(self):
        trajectory = trajectory_with_box()
        truth, shift = Pose(), Pose(0.2, 0, 0)
        points = np.array([[0.5, 0], [0.9, 0]])
        for estimate, projected, cause in (
            (truth, truth, "range_or_raster"),
            (shift, shift, "pose"),
            (truth, shift, "reprojection"),
        ):
            with self.subTest(cause=cause):
                labels = _occlusion_causes(trajectory, projected, Acquisition(truth, estimate), points, margin=0.01)
                self.assertEqual([CAUSES[i] for i in labels], ["visible", cause])

    def test_envelope_comparison_wraps_bearings_and_uses_scaled_sigma(self):
        oracle = ClearanceEnvelope((math.pi,), (0.8,), (0.04,), ("parallax_verified",))
        keyframe = ClearanceEnvelope((-math.pi, 0.0), (0.6, 0.7), (0.08, 0.1), ("prior_only", "abstain"))
        row, = compare_envelopes(oracle, keyframe, 2)
        self.assertEqual(row["keyframe_bearing"], -math.pi)
        self.assertAlmostEqual(row["delta_tau"], -0.2)
        self.assertAlmostEqual(row["delta_lower"], -0.28)
        self.assertEqual(row["keyframe_source"], "prior_only")

    def test_replay_uses_live_oracle_motion_without_changing_the_published_seam(self):
        trajectory = trajectory_with_box()
        trace = io.StringIO()
        oracle = OracleSlam(trajectory)
        replay = ReplaySlam(oracle, trajectory, None, trace)
        shared, control_shared = {}, {}
        cycle, control_cycle = build_cycle(trajectory, slam=replay), build_cycle(trajectory)
        idle = ControlApplication(None, "autonomy", True, "initial_hold", AutonomyControl(), delivered_at_ms=100)
        move = ControlApplication("decision-1", "autonomy", True, "applied", AutonomyControl(throttle=1),
                                  delivered_at_ms=150)
        with patch.object(oracle, "update", wraps=oracle.update) as oracle_update, \
                patch.object(replay.keyframe, "update", wraps=replay.keyframe.update) as keyframe_update:
            for tick, stamp, writes in ((1, 100, (idle,)), (2, 200, (idle, move))):
                name = f"decision-{tick}"
                for runner, memory in ((cycle, shared), (control_cycle, control_shared)):
                    write_host_inputs(memory, mode="autonomy", user_steering=None, user_throttle=None,
                                      control_applications=writes)
                    context = DecisionFrameContext(name, tick, stamp, shared_memory=memory,
                                                   sensor_frame=decision_sensor_frame(name, stamp))
                    require_no_plugin_error(runner, runner.run(context))
                self.assertEqual(SEAM.read(shared), SEAM.read(control_shared))
                self.assertIs(oracle_update.call_args.args[1], keyframe_update.call_args.args[1])
                self.assertEqual(oracle_update.call_args.kwargs, keyframe_update.call_args.kwargs)
                if tick == 1:
                    trajectory.record(SimPose(1, 0.1, 0, 0), 1, 0)
                    trajectory.record(SimPose(2, 0.2, 0, 0), 1, 0)
        first, second = [json.loads(line) for line in trace.getvalue().splitlines()]
        self.assertEqual(first["true_pose"], [0, 0, 0])
        self.assertEqual(second["true_pose"], [0.1, 0, 0])
        self.assertTrue(any(cert["control"]["throttle"] == 1 for cert in second["applied_controls"]))
        self.assertEqual(len(second["envelope"]), len(SEAM.read(shared).envelope.bearings))
        self.assertEqual(replay.summary()["counts"]["decisions"], 2)

    def test_keyframe_driven_replay_publishes_keyframe_estimate(self):
        trajectory = trajectory_with_box()
        keyframe = KeyframeTopometricSlam(footprint_radius=trajectory.scene.action_seconds(trajectory.scene.radius))
        trace = io.StringIO()
        replay = ReplaySlam(HandicappedOracleSlam(trajectory), trajectory, None, trace, keyframe=keyframe)
        cycle = build_cycle(trajectory, slam=replay)
        shared = {}
        frame = decision_sensor_frame("decision-1", 100)
        require_no_plugin_error(cycle, cycle.run(DecisionFrameContext("decision-1", 1, 100, shared_memory=shared,
                                                                    sensor_frame=frame)))
        row = json.loads(trace.getvalue())
        self.assertEqual(row["driver"], "keyframe")
        self.assertEqual(row["reference"], "handicapped")
        envelope = SEAM.read(shared).envelope
        for item in row["envelope"]:
            self.assertEqual(item["keyframe_tau"], envelope.tau[envelope.bearings.index(item["keyframe_bearing"])])

    def test_handicapped_timeline_keeps_unseen_rear_clearance_bounded(self):
        trajectory = trajectory_with_box()
        obstacle = trajectory.scene.boxes[0]
        trajectory.scene = replace(trajectory.scene, boxes=(obstacle, replace(obstacle, x=-0.5)))
        for handicaps in (frozenset({"range"}), frozenset({"registration"}), HANDICAPS):
            with self.subTest(handicaps=handicaps):
                slam = HandicappedOracleSlam(trajectory, handicaps=handicaps)
                trace = io.StringIO()
                recorder = EvidenceRecorder(slam, trajectory, None, trace)
                cycle = build_cycle(trajectory, slam=recorder)
                shared = {}
                frame = decision_sensor_frame("decision-1", 100)
                result = cycle.run(DecisionFrameContext("decision-1", 1, 100, shared_memory=shared, sensor_frame=frame))
                require_no_plugin_error(cycle, result)
                recorder.record_decision(result)
                row = json.loads(trace.getvalue())
                self.assertEqual(row["envelope"]["provenance"][0], "abstain")
                self.assertLess(row["envelope"]["tau"][0], 0.1)
                self.assertEqual(row["safety"]["polar_abstain_contact_overshoots"], 0)
                self.assertEqual(row["safety"]["polar_monocular_lower_overshoots"], 0)
