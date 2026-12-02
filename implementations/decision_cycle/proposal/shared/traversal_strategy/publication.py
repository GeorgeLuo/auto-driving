"""Where the strategy's proposal plugins publish.

The phase machine writes ``MISSION`` and the recovery plugin writes
``RECOVERY``. Both are proposal publications. The plan and later proposal
plugins read them this tick; memory and the phase machine read them on the next.
"""

from __future__ import annotations

from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission, RecoveryOutcome
from implementations.decision_cycle.shared.publication import Publication

MISSION = Publication("proposal.mission", Mission)
RECOVERY = Publication("proposal.recovery", RecoveryOutcome)
