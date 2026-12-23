import unittest

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle, DecisionSteps
from autonomy.decision_cycle.perception.runner import PerceptionRunner
from autonomy.decision_cycle.proposal.runner import ProposalRunner
from implementations.decision_cycle.memory.providers.keyframe import KeyframeTopometricSlam, TopometricState
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import SLAM
from implementations.decision_cycle.memory.shared.spatial_understanding.values import SlamEstimate
from implementations.decision_cycle.perception.plugins.d1_column_prior.plugin import D1ColumnPrior
from scripts.spatial_benchmark.oracle import OracleSlam
from scripts.spatial_benchmark.run import (
    PluginError, _slam_provider, build_cycle, decision_sensor_frame, require_no_plugin_error,
)
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


class RaisesOnce:
    plugin_id = "broken"

    def __init__(self):
        self.calls = 0

    def propose(self, context):
        self.calls += 1
        if self.calls == 1:
            raise ValueError("synthetic proposal failure")


class BrokenPrior:
    def infer(self, frame, optics):
        raise ValueError("synthetic perception failure")


class RecordingSlam:
    def __init__(self, trajectory):
        self.delegate = OracleSlam(trajectory)
        self.inputs = []

    def update(self, state, inputs, **upstream):
        self.inputs.append(inputs)
        return self.delegate.update(state, inputs, **upstream)


class RunnerCheckTests(unittest.TestCase):
    def test_isolated_proposal_error_aborts_without_reinvoking_plugin(self):
        plugin = RaisesOnce()
        cycle = DecisionCycle(DecisionSteps(proposal=ProposalRunner.from_plugins({"broken": plugin})))
        result = cycle.run(DecisionFrameContext("d1", 1, 100, shared_memory={}))
        self.assertEqual(result.proposal.status, "ok")
        with self.assertRaisesRegex(PluginError, "proposal/broken: ValueError: synthetic proposal failure"):
            require_no_plugin_error(cycle, result)
        self.assertEqual(plugin.calls, 1)

    def test_empty_cycle_has_no_plugin_error(self):
        cycle = DecisionCycle()
        result = cycle.run(DecisionFrameContext("d1", 1, 100, shared_memory={}))
        require_no_plugin_error(cycle, result)

    def test_isolated_perception_error_aborts_the_trial(self):
        plugin = D1ColumnPrior(provider=BrokenPrior())
        cycle = DecisionCycle(DecisionSteps(perception=PerceptionRunner.from_plugins({plugin.plugin_id: plugin})))
        frame = decision_sensor_frame("d1", 100)
        result = cycle.run(DecisionFrameContext("d1", 1, 100, shared_memory={}, sensor_frame=frame))
        with self.assertRaisesRegex(PluginError, "perception/d1_column_prior: ValueError: synthetic perception failure"):
            require_no_plugin_error(cycle, result)

    def _run_two_ticks(self, trajectory, provider):
        cycle = build_cycle(trajectory, slam=provider)
        shared = {}
        for tick in (1, 2):
            name, stamp = f"decision-{tick}", tick * 100
            frame = decision_sensor_frame(name, stamp)
            result = cycle.run(DecisionFrameContext(name, tick, stamp, shared_memory=shared, sensor_frame=frame))
            require_no_plugin_error(cycle, result)
        return shared

    def test_keyframe_selection_keeps_state_in_the_host_and_publishes_the_estimate(self):
        trajectory = trajectory_with_box()
        provider = _slam_provider("keyframe", trajectory)
        self.assertIsInstance(provider, KeyframeTopometricSlam)
        shared = self._run_two_ticks(trajectory, provider)
        held = shared["memory.topometric_slam.state"]
        self.assertIsInstance(held.provider_state, TopometricState)
        self.assertEqual(held.provider_state.timestamp_ms, 200)
        self.assertIsInstance(SLAM.read(shared), SlamEstimate)

    def test_injected_slam_reads_each_decisions_perception(self):
        trajectory = trajectory_with_box()
        provider = RecordingSlam(trajectory)
        self._run_two_ticks(trajectory, provider)
        first, second = provider.inputs
        self.assertEqual(first.boundary.optics_epoch, 0)
        self.assertIsNone(first.tracks)
        self.assertEqual(second.boundary.optics_epoch, 1)
        self.assertEqual((second.tracks.previous_captured_at_ms, second.tracks.captured_at_ms), (100, 200))
        self.assertTrue(second.tracks.tracks)
