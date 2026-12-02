"""Host the calibration provider: the camera's optics and the body's kinematics.

Runs after the contact monitor and reads its contacts from this tick.
Perception reads the published optics on the next tick.
"""

from __future__ import annotations

from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_understanding.hosting import ProviderHost
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import CALIBRATION, CONTACTS


class EmbodimentCalibration(ProviderHost):
    plugin_id = "embodiment_calibration"
    contract = MemoryPluginContract(
        description="Estimates the camera's optics and the body's control-to-motion response.",
        assumptions=("The hosted provider implements CalibrationProvider.",),
    )
    publication = CALIBRATION
    reads = (("contacts", CONTACTS),)
