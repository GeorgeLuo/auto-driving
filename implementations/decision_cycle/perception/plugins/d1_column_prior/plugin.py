"""Host the d1 column model so its prior travels through ordinary observation evidence."""

from __future__ import annotations

from autonomy.decision_cycle.perception.evidence.values import PerceptionEvidenceBatch
from autonomy.decision_cycle.perception.plugin import PerceptionPluginContract, PerceptionPluginInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import CALIBRATION
from implementations.decision_cycle.perception.feeds.camera import CameraFrame, FRONT_CAMERA_RGB_INPUT
from implementations.decision_cycle.perception.shared.spatial_understanding.providers import BoundaryPriorProvider
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import (
    COLUMN_KIND,
    PERSPECTIVE_SIGNAL,
    boundary_evidence,
)


class D1ColumnPrior:
    """Use the previous optical estimate to resample the current camera frame."""

    plugin_id = "d1_column_prior"
    contract = PerceptionPluginContract(
        inputs=(FRONT_CAMERA_RGB_INPUT,),
        state_mode="stateless",
        memory_required=False,
        description="Publish floor-departure columns and the perspective field.",
        emits=(COLUMN_KIND, PERSPECTIVE_SIGNAL),
    )

    def __init__(self, *, provider: BoundaryPriorProvider) -> None:
        self.provider = provider

    def perceive(self, inputs: PerceptionPluginInputs) -> PerceptionEvidenceBatch:
        calibration = CALIBRATION.read(inputs.shared_memory)
        optics = None if calibration is None else calibration.optics
        prior = self.provider.infer(inputs.require("frame", CameraFrame), optics)
        return boundary_evidence(prior, self.plugin_id)
