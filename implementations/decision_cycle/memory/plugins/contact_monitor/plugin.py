"""Host the contact provider: possible contacts, stalls and wedges, progress and the risk budget.

Runs first in memory, so calibration can gate on a contact in the tick it is
detected. It reads calibration and SLAM from the previous tick to confirm
suspects against them.
"""

from __future__ import annotations

from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_understanding.hosting import ProviderHost
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import (
    CALIBRATION,
    CONTACTS,
    SLAM,
)


class ContactMonitor(ProviderHost):
    plugin_id = "contact_monitor"
    contract = MemoryPluginContract(
        description="Detects possible contacts and stalls, tracks progress and the contact-risk budget.",
        assumptions=("The hosted provider implements ContactProvider.",),
    )
    publication = CONTACTS
    reads = (("calibration", CALIBRATION), ("slam", SLAM))
