"""Host the SLAM provider: places, portals, frontiers, the clearance envelope and the origin fix.

Runs after calibration and reads its estimate and the contacts from this tick,
and the clearance scale from the previous tick.
"""

from __future__ import annotations

from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_understanding.hosting import ProviderHost
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import (
    CALIBRATION,
    CLEARANCE_SCALE,
    CONTACTS,
    SLAM,
)


class TopometricSlam(ProviderHost):
    plugin_id = "topometric_slam"
    contract = MemoryPluginContract(
        description="Builds the place graph and the local clearance envelope, and fixes the pose to place 0.",
        assumptions=("The hosted provider implements SlamProvider.",),
    )
    publication = SLAM
    reads = (("calibration", CALIBRATION), ("contacts", CONTACTS), ("clearance", CLEARANCE_SCALE))
