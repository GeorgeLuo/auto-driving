import unittest

import numpy as np

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle, DecisionSteps
from autonomy.decision_cycle.observation.perception_summary import PerceptionSummary
from autonomy.decision_cycle.observation.runner import ObservationRunner
from autonomy.decision_cycle.perception.runner import PerceptionRunner
from autonomy.vehicle import FRONT_CAMERA_SENSOR_ID, SensorFrame, SensorReading
from implementations.decision_cycle.memory.shared.spatial_contract.values import Kinematics
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import CALIBRATION
from implementations.decision_cycle.memory.shared.spatial_understanding.values import Calibration
from implementations.decision_cycle.perception.plugins.d1_column_prior.plugin import D1ColumnPrior
from implementations.decision_cycle.perception.plugins.d1_feature_tracks.plugin import D1FeatureTracks
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import (
    FEATURE_TRACKS,
    read_boundary_prior,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    ColumnPrior,
    FeatureTrack,
    FeatureTracks,
    Optics,
)


def context(stamp, memory, *, with_camera=True):
    frame_id = f"decision-{stamp}"
    reading = SensorReading(
        FRONT_CAMERA_SENSOR_ID, "camera", stamp, value=np.full((3, 4, 3), 17, np.uint8), metadata={"label": frame_id},
    )
    frame = SensorFrame(frame_id, {reading.sensor_id: reading} if with_camera else {}, stamp, stamp)
    return DecisionFrameContext(frame_id, stamp // 100, stamp, shared_memory=memory, sensor_frame=frame)


class FakeColumnProvider:
    def __init__(self):
        self.calls = []
        self.prior = BoundaryPrior((ColumnPrior(0, 0.1, 0.002, 8, 0.05, False),), (0,), (0.1,), 5)

    def infer(self, frame, optics):
        self.calls.append((frame, optics))
        return self.prior


class FakeTrackProvider:
    def update(self, state, frame):
        stamp = frame.captured_at_ms
        if state is None:
            return stamp, None
        return stamp, FeatureTracks(stamp, state, (FeatureTrack((12, 3), (13, 4), 1.0),))


class D1PluginTests(unittest.TestCase):
    def test_column_hosts_the_camera_and_previous_optics_and_emits_observation_evidence(self):
        provider = FakeColumnProvider()
        plugin = D1ColumnPrior(provider=provider)
        cycle = DecisionCycle(DecisionSteps(
            perception=PerceptionRunner.from_plugins({plugin.plugin_id: plugin}),
            observation=ObservationRunner.from_plugins({"perception_summary": PerceptionSummary()}),
        ))
        shared = {}
        cold = cycle.run(context(100, shared))
        optics = Optics(420, 0.2, 0.3, 0.0, (0.0,) * 16, 5)
        CALIBRATION.write(shared, Calibration(optics, Kinematics(1, 1, 1, 1, 0, 0, 1, 1), False, (), ()))
        warm = cycle.run(context(200, shared))
        self.assertEqual([received for _, received in provider.calls], [None, optics])
        frame, _ = provider.calls[-1]
        self.assertEqual(frame.captured_at_ms, 200)
        self.assertEqual(frame.metadata["label"], "decision-200")
        np.testing.assert_array_equal(frame.rgb, np.full((3, 4, 3), 17, np.uint8))
        for result in (cold, warm):
            self.assertEqual(read_boundary_prior(result.observation), provider.prior)
            self.assertEqual(result.observation.things[0].source_plugin_id, "d1_column_prior")

    def test_tracks_warm_up_publish_reset_on_missing_feed_and_warm_up_again(self):
        plugin = D1FeatureTracks(provider=FakeTrackProvider())
        cycle = DecisionCycle(DecisionSteps(perception=PerceptionRunner.from_plugins({plugin.plugin_id: plugin})))
        shared = {}
        first = cycle.run(context(100, shared)).perception
        self.assertEqual(first.plugin_runs[0].status, "warming_up")
        self.assertIsNone(FEATURE_TRACKS.read(shared))
        second = cycle.run(context(200, shared)).perception
        tracks = FEATURE_TRACKS.read(shared)
        self.assertEqual((tracks.previous_captured_at_ms, tracks.captured_at_ms), (100, 200))
        self.assertEqual(tracks.tracks[0].current, (13, 4))
        self.assertEqual(second.plugin_runs[0].status, "empty")
        self.assertEqual((second.signals, second.things), ((), ()))
        missing = cycle.run(context(300, shared, with_camera=False)).perception
        self.assertEqual(missing.plugin_runs[0].status, "unavailable")
        self.assertIsNone(FEATURE_TRACKS.read(shared))
        again = cycle.run(context(400, shared)).perception
        self.assertEqual(again.plugin_runs[0].status, "warming_up")
