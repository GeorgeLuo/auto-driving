"""Host the clearance-scale provider: online conformal recalibration of the envelope's sigma.

Runs after SLAM and reads its estimate and the contacts from this tick.
"""

from __future__ import annotations

from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_understanding.hosting import ProviderHost
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import (
    CLEARANCE_SCALE,
    CONTACTS,
    SLAM,
)


class ClearanceConformal(ProviderHost):
    plugin_id = "clearance_conformal"
    contract = MemoryPluginContract(
        description="Rescales the envelope's sigma so its lower bound keeps its coverage.",
        assumptions=("The hosted provider implements ClearanceScaleProvider.",),
    )
    publication = CLEARANCE_SCALE
    reads = (("slam", SLAM), ("contacts", CONTACTS))
