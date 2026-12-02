"""The perception models, as providers a perception plugin calls.

A provider holds configuration and weights only. History that later frames
need goes in as ``state`` and comes back out, and the hosting plugin keeps it
under its own key, ``perception.<plugin_id>.<name>``, as every plugin keeps its
history in shared memory.
"""

from __future__ import annotations

from typing import Protocol, TypeVar

from implementations.decision_cycle.perception.feeds.camera import CameraFrame
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    FeatureTracks,
    Optics,
)

StateT = TypeVar("StateT")


class BoundaryPriorProvider(Protocol):
    """Per-bearing floor-departure priors with calibrated uncertainty, from one frame."""

    def infer(self, frame: CameraFrame, optics: Optics | None) -> BoundaryPrior:
        """``optics`` is memory's estimate from the previous tick, or None before its first."""


class FeatureTrackProvider(Protocol[StateT]):
    """Sub-pixel correspondences between consecutive frames."""

    def update(self, state: StateT | None, frame: CameraFrame) -> tuple[StateT, FeatureTracks | None]:
        """The next state and this frame's tracks, which are None until a second frame."""
