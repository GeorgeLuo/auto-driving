"""What the perception models produce, and the optics they resample with.

These values may carry pixels, image coordinates and the camera's optics.
Memory reads them; strategy never does.
"""

from __future__ import annotations

from dataclasses import dataclass

from implementations.decision_cycle.shared.units import (
    ActionSeconds,
    LogOdds,
    Milliseconds,
    Pixels,
    Probability,
    Radians,
    Ratio,
)


@dataclass(frozen=True)
class Optics:
    """The camera's slow optical state. Memory estimates it; perception resamples frames with it."""

    focal: Pixels
    distortion: Ratio  # the one-parameter division model's coefficient
    pitch: Radians
    roll: Radians
    covariance: tuple[float, ...]  # row-major 4x4 over (focal, distortion, pitch, roll)
    epoch: int  # increments with each optics update, so stored rays know to re-project
    # The camera's height above the floor in action-seconds (kappa). Floor-plane geometry needs it:
    # the floor homography and a column prior's elevation-to-range conversion. Straight motion
    # observes only focal times kappa, so it stays None until motion has separated them.
    height: ActionSeconds | None = None
    height_sigma: ActionSeconds | None = None


@dataclass(frozen=True)
class ColumnPrior:
    """One bearing's floor-departure hypothesis: a prior, never verified 3D truth."""

    bearing: Radians
    elevation: Radians  # where the floor departs, below the horizon
    elevation_sigma: Radians
    stop: LogOdds  # that the floor stops along this bearing; 0 when abstaining
    jamb: Probability  # a depth discontinuity, such as a door frame or an object's side
    abstain: bool  # the input carried no information, so the column casts no vote


@dataclass(frozen=True)
class BoundaryPrior:
    """The column model's output for one frame, on the bearing grid its optics resampled to."""

    columns: tuple[ColumnPrior, ...]
    up: tuple[Radians, ...]  # the perspective field by region: which way is up
    latitude: tuple[Radians, ...]  # and the latitude, which the optics fit uses
    optics_epoch: int  # the epoch of the optics the frame was resampled with


@dataclass(frozen=True)
class FeatureTrack:
    """One feature followed from the previous frame to this one."""

    previous: tuple[Pixels, Pixels]
    current: tuple[Pixels, Pixels]
    min_eigenvalue: float  # of the structure tensor: how observable the feature's motion is


@dataclass(frozen=True)
class FeatureTracks:
    """Correspondences between two frames, in image coordinates."""

    captured_at_ms: Milliseconds
    previous_captured_at_ms: Milliseconds
    tracks: tuple[FeatureTrack, ...]
    # Width and height of the frames the coordinates are in. The principal point is the image
    # centre, so a consumer needs the size to turn a coordinate into a bearing.
    image_size: tuple[Pixels, Pixels] | None = None
