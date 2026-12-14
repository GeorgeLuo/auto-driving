"""Diagnostics of each dock decision, for the run trace only: no plugin reads them back.

The ledger records both operands of the graph-only fallback condition, the ordinary terminal leg, the
ordinary and selected commands, the live pose against the stop box, and how the previous decision's
published autonomy application reconciles with the dock leg then in force (``plan_control_metadata``
identity, applied flag and signed throttle). Missing identity is recorded as unknown, never inferred.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Protocol

from autonomy.decision_cycle.action.publication import read_control_applications
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import Capture, StopBox

LEDGER_KEY = "proposal.homing.dock_ledger"
PLUGIN_ID = "homing"


class Commit(Protocol):
    direction: int
    leg: Capture | None


@dataclass(frozen=True)
class DockLedger:
    """One dock decision: fallback operands, legs, commands, live box membership and the prior application."""

    tick: int
    reason: str
    graph_only: bool
    leg_found: bool
    anchor_exhausted: bool
    leg: str | None  # "<kind><+|->" of the ordinary terminal leg
    ordinary: float | None  # ordinary command throttle
    applied: float | None  # selected command throttle
    staged: int  # staged commit direction
    distance: float  # live distance to the origin
    heading: float  # live absolute heading error
    in_box: bool  # live pose inside the nominal stop box
    prior_plugin: str | None  # the sole contributing plugin of the latest autonomy application, if identified
    prior_composed: bool  # that plan was composed (e.g. a filtered cap) rather than selected
    prior_throttle: float | None  # its signed throttle
    prior_credit: bool  # an applied homing command in the direction of the leg then in force

    @classmethod
    def of(cls, context: DecisionFrameContext, *, reason: str, measurement: OriginFix, box: StopBox,
           previous: Commit, ordinary: tuple[ProposedVehicleCommand | None, Capture | None, bool], staged: Commit,
           command: ProposedVehicleCommand | None, graph_only: bool, exhausted: bool) -> DockLedger:
        ordinary_command, leg, leg_found = ordinary
        distance = math.hypot(measurement.x, measurement.z)
        heading = abs(math.remainder(measurement.heading, math.tau))
        plugin, throttle, applied, composed = _prior(context)
        credit = applied and plugin == PLUGIN_ID and throttle is not None and throttle * previous.direction > 0.0
        return cls(
            tick=context.frame_index, reason=reason, graph_only=graph_only, leg_found=leg_found,
            anchor_exhausted=exhausted, leg=_leg(leg),
            ordinary=None if ordinary_command is None else ordinary_command.throttle,
            applied=None if command is None else command.throttle, staged=staged.direction,
            distance=distance, heading=heading, in_box=distance <= box.position and heading <= box.heading,
            prior_plugin=plugin, prior_composed=composed, prior_throttle=throttle, prior_credit=credit,
        )

    def as_trace(self) -> dict[str, object]:
        return {key: round(value, 4) if isinstance(value, float) else value for key, value in vars(self).items()}


def _leg(leg: Capture | None) -> str | None:
    return None if leg is None else f"{leg.kind}{'+' if leg.arc.direction > 0 else '-'}"


def _prior(context: DecisionFrameContext) -> tuple[str | None, float | None, bool, bool]:
    """The latest autonomy application's sole contributing plugin, signed throttle, applied flag, and composition.

    Selected plans carry ``plugin_id``; composed plans (a filtered cap) only the ``plugin_ids`` contribution
    array. A plan with several contributors, or none recorded, has no single proposer: unknown.
    """
    autonomy = [item for item in read_control_applications(context.shared_memory) or () if item.mode == "autonomy"]
    if not autonomy:
        return None, None, False, False
    latest = autonomy[-1]
    metadata = latest.control.metadata
    contributors = metadata.get("plugin_ids")
    sole = contributors[0] if isinstance(contributors, list) and len(contributors) == 1 else None
    plugin = sole if isinstance(sole, str) else None
    composed = "plugin_ids" in metadata and "proposal_id" not in metadata
    return plugin, latest.control.throttle, latest.applied, composed
