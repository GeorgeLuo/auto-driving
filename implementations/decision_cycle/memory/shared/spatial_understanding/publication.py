"""Where the understanding providers' values live in memory.

Each is a memory publication its hosting plugin rewrites every update. Later
memory plugins read them this tick. Plugins that run earlier read the previous
tick's: the contact detector reads ``CALIBRATION`` and ``SLAM``, SLAM reads
``CLEARANCE_SCALE``, and perception reads ``CALIBRATION`` to resample its
next frame. Strategy reads none of them.
"""

from __future__ import annotations

from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)
from implementations.decision_cycle.shared.publication import Publication

CONTACTS = Publication("memory.contacts", Contacts)
CALIBRATION = Publication("memory.calibration", Calibration)
SLAM = Publication("memory.slam", SlamEstimate)
CLEARANCE_SCALE = Publication("memory.clearance_scale", ClearanceScale)
