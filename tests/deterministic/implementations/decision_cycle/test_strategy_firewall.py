"""The production strategy must decide using only its documented inputs."""

from collections.abc import MutableMapping
from contextlib import contextmanager
from dataclasses import replace
import unittest
from unittest.mock import patch

import numpy as np

from autonomy.decision_cycle.action.publication import CONTROL_APPLICATIONS_KEY, MODE_KEY, write_host_inputs
from autonomy.decision_cycle.observation.perception_summary import observation_from_perception
from autonomy.decision_cycle.observation.publication import write_observation
from autonomy.decision_cycle.perception.evidence.values import PerceptionSignal
from autonomy.decision_cycle.perception.interface import PERCEPTION_TEXT_SCHEMA, PerceptionText
from autonomy.decision_cycle.plan.runner import PlanRunner
from autonomy.decision_cycle.proposal.runner import ProposalRunner
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from autonomy.shared_memory import plugin_call_memory
from autonomy.vehicle import FRONT_CAMERA_SENSOR_ID, SensorFrame, SensorReading
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import EpistemicNeed, RiskBudget
from implementations.decision_cycle.perception.feeds.camera import CameraFrame
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import FEATURE_TRACKS
from implementations.decision_cycle.perception.shared.spatial_understanding.values import FeatureTrack, FeatureTracks
from implementations.decision_cycle.plan.plugins.risk_filter.plugin import RiskFilter
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.plugins.frontier_explorer.plugin import (
    APPROACH_KEY, COMMIT_KEY, PROGRESS_KEY, SUBGOAL_KEY, FrontierExplorer,
)
from implementations.decision_cycle.proposal.plugins.homing.plugin import (
    DOCK_KEY, HOME_KEY, PENDING_KEY, REACQUIRE_KEY, Homing,
)
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import PhaseState
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import STATE_KEY, MissionFsm
from implementations.decision_cycle.proposal.plugins.recovery.plugin import EPISODE_KEY, HOLD_KEY, Recovery
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, REACQUIRE, RECOVERY
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract, context, envelope, fix, frontier


READABLE = frozenset({
    SEAM.key, MISSION.key, RECOVERY.key, REACQUIRE.key, FILTER.key, STATE_KEY, EPISODE_KEY,
    CONTROL_APPLICATIONS_KEY, MODE_KEY,
})
PRIVATE_READS = frozenset({
    ("proposal/frontier_explorer", APPROACH_KEY),
    ("proposal/frontier_explorer", COMMIT_KEY),
    ("proposal/frontier_explorer", PROGRESS_KEY),
    ("proposal/frontier_explorer", SUBGOAL_KEY),
    ("proposal/homing", DOCK_KEY),
    ("proposal/homing", HOME_KEY),
    ("proposal/homing", PENDING_KEY),
    ("proposal/homing", REACQUIRE_KEY),
    ("proposal/recovery", HOLD_KEY),
})


class ReadAuditMap(MutableMapping):
    """Log plugin lookups, including misses and reads made by enumerating the map."""

    def __init__(self):
        self._values = {}
        self.reads = set()
        self.reader = None

    def _record(self, keys):
        if self.reader is not None:
            self.reads.update((self.reader, key) for key in keys)

    def __getitem__(self, key):
        self._record((key,))
        return self._values[key]

    def __setitem__(self, key, value):
        self._values[key] = value

    def __delitem__(self, key):
        del self._values[key]

    def __iter__(self):
        for key in self._values:
            self._record((key,))
            yield key

    def __len__(self):
        self._record(self._values)
        return len(self._values)


@contextmanager
def audit_plugin_call(shared, step, plugin_id):
    # The real runner also reads the map before and after each invocation to check write ownership.
    with plugin_call_memory(shared, step, plugin_id):
        shared.reader = f"{step}/{plugin_id}"
        try:
            yield
        finally:
            shared.reader = None


def pixel_inputs(shared, frame_id, stamp):
    pixels = np.full((4, 6, 3), 175, dtype=np.uint8)
    camera = CameraFrame(FRONT_CAMERA_SENSOR_ID, stamp, pixels)
    reading = SensorReading(camera.sensor_id, "camera", stamp, value=pixels)
    sensor_frame = SensorFrame(frame_id, {reading.sensor_id: reading}, stamp, stamp)
    evidence = PerceptionText(PERCEPTION_TEXT_SCHEMA, "frame", "ok",
                              (PerceptionSignal("front_camera_available", True),), ())
    shared["perception.frame.rgb"] = camera
    shared["perception.current"] = evidence
    FEATURE_TRACKS.write(shared, FeatureTracks(stamp, stamp - 100, (FeatureTrack((1, 1), (2, 1), 0.8),)))
    write_observation(shared, observation_from_perception(
        observation_id=frame_id, sensor_frame=sensor_frame, perception=evidence, created_at_ms=stamp,
    ))
    return sensor_frame


def phase_inputs(tick, phase):
    state = PhaseState(phase=phase, since=tick, target="edge", target_budget=tick + 10)
    seam = contract(frame_index=tick, timestamp_ms=tick * 100, origin_fix=fix(0.3))
    if phase in ("explore", "epistemic_probe", "loop_close"):
        seam = replace(seam, graph=replace(seam.graph, frontiers=(replace(frontier(), failed_attempts=1),)))
    if phase in ("cold_start", "epistemic_probe"):
        need = EpistemicNeed("parallax_at", "rotational_sweep", 0, 1, "moderate_speed", tick, 0.15)
        seam = replace(seam, envelope=envelope(0.0, provenance="abstain"), needs=(need,),
                       risk=RiskBudget(0, 0, 0, 0.02, 0.02, 0.25))
    if phase == "home":
        seam = replace(seam, origin_fix=fix(0.8))
    return state, seam


class StrategyFirewallTests(unittest.TestCase):
    def replay(self, *, with_pixels, audit=False):
        shared = ReadAuditMap()
        propose = ProposalRunner.from_plugins({
            "mission_fsm": MissionFsm(), "frontier_explorer": FrontierExplorer(),
            "homing": Homing(), "recovery": Recovery(),
        })
        plan = PlanRunner.from_plugins({"risk_filter": RiskFilter()})
        phases = ("cold_start", "explore", "epistemic_probe", "loop_close",
                  "home", "dock", "recover", "safe_hold", "stop", "stuck_reported")
        outputs = []
        for tick, phase in enumerate(phases, start=1):
            state, seam = phase_inputs(tick, phase)
            shared[STATE_KEY] = state
            FILTER.write(shared, FilterOutcome(tick - 1, "feasible", None, None, "recorded verdict"))
            previous = ControlApplication("previous", "autonomy", True, "applied", AutonomyControl(throttle=0.2))
            write_host_inputs(shared, mode="autonomy", user_steering=None, user_throttle=None,
                              control_applications=(previous,))
            ctx = context(shared, tick, seam)
            if with_pixels:
                ctx = replace(ctx, sensor_frame=pixel_inputs(shared, ctx.frame_id, ctx.timestamp_ms))
            result = propose(ctx)
            planned = plan(ctx, result)
            self.assertEqual(result.status, "ok")
            self.assertFalse([candidate for candidate in result.candidates if candidate.lifecycle == "error"])
            self.assertIsNotNone(planned, plan.last_error)
            self.assertEqual(MISSION.read(shared).phase, phase)
            outputs.append((MISSION.read(shared), RECOVERY.read(shared), FILTER.read(shared), result, planned))
        if audit:
            self.assertTrue(shared.reads)
            self.assertEqual(sorted((plugin, key) for plugin, key in shared.reads
                                    if key not in READABLE and (plugin, key) not in PRIVATE_READS), [],
                             "strategy read a key outside its allow-list")
        return outputs

    def test_strategy_reads_only_allowlisted_shared_memory_keys(self):
        with patch("autonomy.decision_cycle.runner.plugin_call_memory", audit_plugin_call):
            self.replay(with_pixels=True, audit=True)

    def test_pixel_blind_replay_produces_identical_publications_and_commands(self):
        self.assertEqual(self.replay(with_pixels=False), self.replay(with_pixels=True))
