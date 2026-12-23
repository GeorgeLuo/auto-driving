"""What every understanding provider reads on a tick, gathered from shared memory.

Memory runs after perception and the observation and before strategy. So the
perception values are this tick's, while the mission and recovery outcome are
the previous tick's: what strategy was attempting when the motion that is now
observable was commanded.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import TYPE_CHECKING

from autonomy.decision_cycle.action.publication import control_applications_over
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.observation.publication import read_observation
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import (
    FEATURE_TRACKS,
    read_boundary_prior,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    FeatureTracks,
)
from implementations.decision_cycle.shared.units import Milliseconds, Ticks

if TYPE_CHECKING:
    from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission, RecoveryOutcome


@dataclass(frozen=True)
class UnderstandingInputs:
    frame_index: Ticks
    timestamp_ms: Milliseconds
    boundary: BoundaryPrior | None
    tracks: FeatureTracks | None
    controls: tuple[ControlApplication, ...] | None  # None when the commanded motion is unknown
    mission: Mission | None
    recovery: RecoveryOutcome | None


def read_understanding_inputs(context: DecisionFrameContext, *, since_ms: int) -> UnderstandingInputs:
    """This tick's inputs. ``since_ms`` is when the hosting plugin last updated."""
    # Only the host reads strategy publications. Estimators import the input type independently.
    from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, RECOVERY

    shared_memory = context.shared_memory
    return UnderstandingInputs(
        frame_index=context.frame_index,
        timestamp_ms=context.timestamp_ms,
        boundary=read_boundary_prior(read_observation(shared_memory)),
        tracks=FEATURE_TRACKS.read(shared_memory),
        controls=control_applications_over(shared_memory, since_ms, context.timestamp_ms),
        mission=MISSION.read(shared_memory),
        recovery=RECOVERY.read(shared_memory),
    )
