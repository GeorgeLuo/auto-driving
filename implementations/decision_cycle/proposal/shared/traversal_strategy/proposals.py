"""Candidates the strategy's proposal plugins return.

A plugin the mission has not put in charge returns ``inactive``. A driving
candidate cites the spatial contract as its source, since strategy reads
nothing else from memory.
"""

from __future__ import annotations

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand, SourceRef
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM


def drive(plugin_id: str, context: DecisionFrameContext, command: ProposedVehicleCommand, reason: str,
          *, confidence: float) -> ActionProposal:
    return ActionProposal(
        plugin_id=plugin_id, frame_id=context.frame_id, lifecycle="fresh", freshness="fresh", available=True,
        confidence=confidence, reason=reason[:240], command=command,
        source_refs=(SourceRef(kind="memory_record", id=SEAM.key),),
    )


def inactive(plugin_id: str, context: DecisionFrameContext, reason: str) -> ActionProposal:
    return ActionProposal(
        plugin_id=plugin_id, frame_id=context.frame_id, lifecycle="inactive", freshness="none",
        confidence=None, reason=reason[:240], command=None,
    )
