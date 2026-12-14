"""Diagnostics of each dock decision, for the run trace only: no plugin reads them back.

The ledger records both operands of the graph-only fallback condition, the ordinary terminal leg, the
ordinary and selected commands, the live pose against the stop box, and how the previous decision's
published autonomy application reconciles with the dock leg then in force (``plan_control_metadata``
identity, applied flag and signed throttle). Missing identity is recorded as unknown, never inferred.
``prior_application`` is that one reconciliation; the dock policy reads the same result to know which
command is still being driven through the next reaction interval, and ``credit`` classifies it against
the proposal homing staged last decision, so the policy confirms a staged leg only on an outcome the
ledger records identically.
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
    prior_credit: bool  # the staged proposal was credited (``credit == CREDITED``)
    credit: str  # the reconciliation outcome of the staged proposal (``credit``)
    prior_proposal: str | None  # the application's proposal identity, if a single one was recorded

    @classmethod
    def of(cls, context: DecisionFrameContext, *, reason: str, measurement: OriginFix, box: StopBox,
           ordinary: tuple[ProposedVehicleCommand | None, Capture | None, bool], staged: Commit,
           command: ProposedVehicleCommand | None, graph_only: bool, exhausted: bool, outcome: str) -> DockLedger:
        ordinary_command, leg, leg_found = ordinary
        distance = math.hypot(measurement.x, measurement.z)
        heading = abs(math.remainder(measurement.heading, math.tau))
        prior = prior_application(context)
        plugin, throttle, composed = prior.plugin, prior.throttle, prior.composed
        return cls(
            tick=context.frame_index, reason=reason, graph_only=graph_only, leg_found=leg_found,
            anchor_exhausted=exhausted, leg=_leg(leg),
            ordinary=None if ordinary_command is None else ordinary_command.throttle,
            applied=None if command is None else command.throttle, staged=staged.direction,
            distance=distance, heading=heading, in_box=distance <= box.position and heading <= box.heading,
            prior_plugin=plugin, prior_composed=composed, prior_throttle=throttle, prior_credit=outcome == CREDITED,
            credit=outcome, prior_proposal=prior.proposal_id,
        )

    def as_trace(self) -> dict[str, object]:
        return {key: round(value, 4) if isinstance(value, float) else value for key, value in vars(self).items()}


def _leg(leg: Capture | None) -> str | None:
    return None if leg is None else f"{leg.kind}{'+' if leg.arc.direction > 0 else '-'}"


@dataclass(frozen=True)
class PriorApplication:
    """The latest autonomy application: its sole contributing plugin, command, applied flag and composition."""

    plugin: str | None = None
    throttle: float | None = None
    steering: float | None = None
    applied: bool = False
    composed: bool = False
    proposal_id: str | None = None  # the selected proposal, or a composed plan's sole contribution
    contributors: int = 0  # recorded contributions; several mean no single proposer
    manual: bool = False  # the latest application of any mode is not autonomous

    @property
    def homing(self) -> bool:
        """An applied command whose sole proposer is homing."""
        return self.applied and self.plugin == PLUGIN_ID and self.throttle is not None

    @property
    def motion(self) -> tuple[float, float] | None:
        """``(steering, signed throttle)`` of an applied homing command, else None (unknown or another driver)."""
        if not self.homing or self.steering is None or self.throttle is None:
            return None
        return self.steering, self.throttle


def prior_application(context: DecisionFrameContext) -> PriorApplication:
    """The latest autonomy application, reconciled to a single proposer.

    Selected plans carry ``plugin_id``; composed plans (a filtered cap) only the ``plugin_ids`` contribution
    array. A plan with several contributors, or none recorded, has no single proposer: unknown.
    """
    applications = read_control_applications(context.shared_memory) or ()
    manual = bool(applications) and applications[-1].mode != "autonomy"
    autonomy = [item for item in applications if item.mode == "autonomy"]
    if not autonomy:
        return PriorApplication(manual=manual)
    latest = autonomy[-1]
    metadata = latest.control.metadata
    contributors = metadata.get("plugin_ids")
    sole = contributors[0] if isinstance(contributors, list) and len(contributors) == 1 else None
    plugin = sole if isinstance(sole, str) else None
    composed = "plugin_ids" in metadata and "proposal_id" not in metadata
    proposals = metadata.get("proposal_ids")
    selected = metadata.get("proposal_id")
    if isinstance(selected, str):
        proposal = selected
    elif composed and isinstance(proposals, list) and len(proposals) == 1 and isinstance(proposals[0], str):
        proposal = proposals[0]
    else:
        proposal = None
    count = len(contributors) if isinstance(contributors, list) else 0
    return PriorApplication(plugin, latest.control.throttle, latest.control.steering, latest.applied, composed,
                            proposal, count, manual)


CREDITED = "credited"
NO_STAGE = "none"


def credit(prior: PriorApplication, *, proposal_id: str | None, direction: int, consumed: str | None) -> str:
    """How the latest application reconciles with the proposal homing staged last decision.

    ``credited`` only for an applied autonomy command whose single proposal identity is the staged one,
    not already consumed, moving in the staged direction (any sign for a staged halt). Every other
    outcome leaves the last confirmed state in force: ``manual`` control, ``vetoed`` (not applied),
    ``displaced`` (another plugin or several contributors), ``unknown`` (no identity recorded),
    ``consumed`` (the application was credited before), ``stale`` (an older homing proposal) and
    ``wrong_sign``.
    """
    if proposal_id is None:
        return NO_STAGE
    if prior.manual:
        return "manual"
    if prior.throttle is None:
        return "unknown"
    if not prior.applied:
        return "vetoed"
    if prior.contributors > 1 or (prior.plugin is not None and prior.plugin != PLUGIN_ID):
        return "displaced"
    if prior.proposal_id is None or prior.plugin is None:
        return "unknown"
    if prior.proposal_id == consumed:
        return "consumed"
    if prior.proposal_id != proposal_id:
        return "stale"
    if direction and prior.throttle * direction <= 0.0:
        return "wrong_sign"
    return CREDITED
