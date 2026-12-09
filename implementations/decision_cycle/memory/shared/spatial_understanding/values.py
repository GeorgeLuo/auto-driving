"""What the understanding providers publish in memory.

Each value mixes estimates strategy may see with ones it may not. The seam
plugin copies the camera-free parts into the spatial contract and leaves the
rest, such as the optics, in memory.
"""

from __future__ import annotations

from dataclasses import dataclass

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    CalibrationAxis,
    ClearanceEnvelope,
    ContactEvent,
    EpistemicNeed,
    Kinematics,
    OriginFix,
    PlaceGraph,
    Progress,
    RiskBudget,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics
from implementations.decision_cycle.shared.units import ActionSeconds, Probability, Ratio, Ticks


@dataclass(frozen=True)
class Contacts:
    """What the contact detector publishes: possible contacts, progress and the risk budget."""

    events: tuple[ContactEvent, ...]  # new suspects and newly confirmed events this tick
    progress: Progress
    risk: RiskBudget
    freeze_until: Ticks  # calibration holds its optics through this tick after a contact


@dataclass(frozen=True)
class Calibration:
    """Self-calibration on two timescales: slow optics and fast actuation."""

    optics: Optics  # stays in memory; perception resamples with it on the next tick
    kinematics: Kinematics  # crosses into the contract as is
    cold_optics: bool
    unexcited_axes: tuple[CalibrationAxis, ...]
    needs: tuple[EpistemicNeed, ...]  # motion that would excite those axes
    # The camera's height above the floor in action-seconds (kappa = h / s). Floor-range
    # projection and the floor-plane homography need it. It couples to the speed gauge s, so it
    # lives here rather than in Optics, and it stays left of the seam. Straight motion observes
    # only focal length times kappa, so it is None until calibration has separated them; SLAM
    # then abstains on floor geometry instead of assuming a constant.
    camera_height_tau: ActionSeconds | None = None


@dataclass(frozen=True)
class SlamEstimate:
    """What topometric SLAM publishes each tick."""

    graph: PlaceGraph
    envelope: ClearanceEnvelope  # sigma before the clearance scale applies
    origin_fix: OriginFix | None
    needs: tuple[EpistemicNeed, ...]  # bearings that need parallax or a contact probe
    aperture_limited: bool
    # state.pose, the frame the clearance envelope was built in. Dock driving reads it.
    envelope_pose: OriginFix | None = None


@dataclass(frozen=True)
class ClearanceScale:
    """Online conformal recalibration of the envelope's sigma."""

    quantile: Ratio  # multiplies sigma before strategy sees it
    miscoverage: Probability  # the current target rate of clearance overestimates
