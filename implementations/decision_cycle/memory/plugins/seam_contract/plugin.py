"""Publish the spatial contract, the only memory key strategy reads.

Select it last in memory, after every understanding host, so strategy reads
one consistent contract composed from this tick's publications.
"""

from __future__ import annotations

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import (
    CALIBRATION,
    CLEARANCE_SCALE,
    CONTACTS,
    SLAM,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.seam import compose_spatial_contract


class SeamContract:
    plugin_id = "seam_contract"
    contract = MemoryPluginContract(
        description="Composes the camera-free spatial contract from the understanding publications.",
    )

    def update(self, context: DecisionFrameContext) -> None:
        shared_memory = context.shared_memory
        if shared_memory is None:
            return
        SEAM.write(shared_memory, compose_spatial_contract(
            frame_index=context.frame_index, timestamp_ms=context.timestamp_ms,
            contacts=CONTACTS.read(shared_memory), calibration=CALIBRATION.read(shared_memory),
            slam=SLAM.read(shared_memory), clearance=CLEARANCE_SCALE.read(shared_memory),
        ))
