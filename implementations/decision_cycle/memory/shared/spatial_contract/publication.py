"""Where memory publishes the spatial contract.

The last memory plugin writes one ``SpatialContract`` at ``SEAM`` every tick.
It is the only memory key a proposal or plan plugin reads, so strategy acts on
one consistent world state and never on the estimates behind it. A candidate
built from it cites ``SEAM.key`` as a ``memory_record`` source.
"""

from __future__ import annotations

from implementations.decision_cycle.memory.shared.spatial_contract.values import SpatialContract
from implementations.decision_cycle.shared.publication import Publication

SEAM = Publication("memory.seam", SpatialContract)
