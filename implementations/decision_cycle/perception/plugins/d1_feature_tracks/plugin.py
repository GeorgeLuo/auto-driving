"""Host the d1 tracker and keep image-space correspondences available to memory."""

from __future__ import annotations

from typing import Generic, TypeVar, cast

from autonomy.decision_cycle.perception.evidence.values import PerceptionEvidenceBatch
from autonomy.decision_cycle.perception.plugin import (
    PerceptionPluginContract,
    PerceptionPluginInputs,
    PerceptionPluginWarmingUp,
)
from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.perception.feeds.camera import CameraFrame, FRONT_CAMERA_RGB_INPUT
from implementations.decision_cycle.perception.shared.spatial_understanding.providers import FeatureTrackProvider
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import FEATURE_TRACKS

StateT = TypeVar("StateT")


class D1FeatureTracks(Generic[StateT]):
    """Keep the previous-frame state in host memory and publish only complete pairs."""

    plugin_id = "d1_feature_tracks"
    contract = PerceptionPluginContract(
        inputs=(FRONT_CAMERA_RGB_INPUT,),
        state_mode="pairwise",
        memory_required=True,
        description="Publish consecutive image-space feature correspondences for calibration and SLAM.",
    )
    STATE_KEY = "perception.d1_feature_tracks.state"

    def __init__(self, *, provider: FeatureTrackProvider[StateT]) -> None:
        # Bind the model operation once. Per-frame state belongs to the host map.
        self.track_pair = provider.update

    def reset(self, shared_memory: SharedMemory | None = None) -> None:
        """Drop the pair on a missing frame or reset so memory cannot read stale tracks."""
        if shared_memory is not None:
            shared_memory.pop(self.STATE_KEY, None)
            shared_memory.pop(FEATURE_TRACKS.key, None)

    def perceive(self, inputs: PerceptionPluginInputs) -> PerceptionEvidenceBatch:
        shared_memory = inputs.shared_memory
        if shared_memory is None:
            raise ValueError(f"{self.plugin_id} requires host shared memory")
        previous = cast(StateT | None, shared_memory.get(self.STATE_KEY))
        state, tracks = self.track_pair(previous, inputs.require("frame", CameraFrame))
        shared_memory[self.STATE_KEY] = state
        if tracks is None:
            raise PerceptionPluginWarmingUp("first frame: no pair yet")
        FEATURE_TRACKS.write(shared_memory, tracks)
        return PerceptionEvidenceBatch()
