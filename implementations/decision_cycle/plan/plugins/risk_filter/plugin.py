"""Risk filter: bounds the speed of the candidate the mission put in charge.

The bound is the spec's closed form. The body must be able to stop inside the
lower clearance bound along the arc it is commanded to drive, so
v_max = (travel_lb - margin) / (lag + horizon) when braking is immediate, with
travel_lb the clear travel along that arc (``clear_travel``, as planning
measures it). A ±sector around the heading would reject an arc that turns
away from a doorway's jamb. The lower bound uses the mission's per-decision
contact budget, and the creep speed is the floor while any travel is clear. A command within the cap passes as a
selected plan and a faster one is slowed in a composed plan. When no travel
along the arc is clear the plan idles and the verdict is a rejection, which
the mission reads next tick. The full CBF-QP of the spec is not implemented.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.plan.values import ActionPlan, PlanContribution
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import SpatialContract
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome, FilterStatus
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    STEP, ZERO_PARALLAX_CAP, ZERO_PARALLAX_MARGIN, clear_travel, crosses_zero_parallax, steering_curvature, sweep_needs,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission

SWEEP_SECTOR = math.pi / 12


@dataclass(frozen=True)
class Verdict:
    status: FilterStatus
    throttle: float
    barrier: float | None
    reason: str


class RiskFilter:
    plugin_id = "risk_filter"

    def __init__(
        self, *, margin: float = 0.02, horizon_s: float = 0.1,
        zero_parallax_margin: float = ZERO_PARALLAX_MARGIN, zero_parallax_cap: float = ZERO_PARALLAX_CAP,
    ) -> None:
        self.margin = margin  # action-seconds kept between the stopped body and a boundary
        self.horizon_s = horizon_s  # seconds until the next decision can change the command
        self.zero_parallax_margin = zero_parallax_margin
        self.zero_parallax_cap = zero_parallax_cap

    def plan(self, context: DecisionFrameContext, candidates: tuple[ActionProposal, ...]) -> ActionPlan:
        shared_memory = context.shared_memory
        contract, mission = SEAM.read(shared_memory), MISSION.read(shared_memory)
        if shared_memory is None:
            return self._idle(context, candidates)
        if mission is None or contract is None:
            return self._without_candidate(context, candidates)
        active = next((candidate for candidate in candidates if candidate.plugin_id == mission.active_plugin
                       and candidate.is_active(context.frame_id)), None)
        if active is None or active.command is None:
            return self._without_candidate(context, candidates)
        verdict = self.govern(active.command, contract, mission)
        FILTER.write(shared_memory, FilterOutcome(context.frame_index, verdict.status, verdict.barrier, 0.0,
                                                  verdict.reason))
        if verdict.status == "rejected":
            return self._idle(context, candidates)
        if verdict.status == "feasible":
            return ActionPlan(
                frame_id=context.frame_id, timestamp_ms=context.timestamp_ms, status="selected",
                candidates=candidates, selector_id=self.plugin_id, selected_proposal_id=active.proposal_id,
                contributions=(PlanContribution(active.proposal_id, active.plugin_id),),
                command=active.command, reason=active.reason, confidence=active.confidence,
            )
        return ActionPlan(
            frame_id=context.frame_id, timestamp_ms=context.timestamp_ms, status="composed", candidates=candidates,
            selector_id=self.plugin_id,
            contributions=(PlanContribution(active.proposal_id, active.plugin_id, 1.0, "filtered"),),
            command=ProposedVehicleCommand(steering=active.command.steering, throttle=verdict.throttle),
            reason=f"{verdict.reason}: {active.reason}"[:240], confidence=active.confidence,
        )

    def govern(self, command: ProposedVehicleCommand, contract: SpatialContract, mission: Mission) -> Verdict:
        kinematics = contract.kinematics
        if command.throttle == 0.0:
            return Verdict("feasible", command.throttle, None, "no motion")
        if kinematics is None:
            return Verdict("rejected", 0.0, None, "motion requires kinematics")
        if abs(command.throttle) < 1e-9:
            return Verdict("feasible", command.throttle, None, "no motion")
        direction = 1 if command.throttle > 0 else -1
        curvature = steering_curvature(command.steering, kinematics)
        reaction = kinematics.lag + self.horizon_s
        stopping = abs(command.throttle) * reaction
        # Query past the braking margin, so open floor is not capped by the query length itself.
        need = max(stopping + self.zero_parallax_margin + STEP, 2 * STEP)
        bound, _ = clear_travel(contract.envelope, curvature, direction, length=need,
                                z_score=NormalDist().inv_cdf(1.0 - mission.eps), margin=self.margin)
        barrier = bound - stopping
        if bound <= 0.0:
            if self._allows_sweep(contract, mission, command.throttle, curvature, stopping):
                return Verdict("feasible", command.throttle, barrier, "requested near-field sweep")
            return Verdict("rejected", 0.0, barrier, "no clear travel along the arc")
        # Dock may creep below mission.creep_speed. Every other phase keeps that floor.
        if mission.phase == "dock":
            cap = min(1.0, bound / reaction)
        else:
            cap = max(mission.creep_speed, min(1.0, bound / reaction))
        if crosses_zero_parallax(contract.envelope, curvature, direction, min(stopping, bound)):
            if mission.phase == "dock":
                braking_cap = max(0.0, (bound - self.zero_parallax_margin) / reaction)
            else:
                braking_cap = max(mission.creep_speed, (bound - self.zero_parallax_margin) / reaction)
            cap = min(cap, self.zero_parallax_cap, braking_cap)
        if abs(command.throttle) <= cap:
            return Verdict("feasible", command.throttle, barrier, "within the speed cap")
        return Verdict("filtered", direction * cap, barrier, f"capped at {cap:.2f}")

    def _allows_sweep(self, contract: SpatialContract, mission: Mission, throttle: float,
                      curvature: float, stopping: float) -> bool:
        """An explicit sweep may probe unknown space at creep within the contact budget."""
        need, risk = mission.serving, contract.risk
        if need is None or need not in sweep_needs(contract) or risk is None:
            return False
        if risk.probe_rate >= risk.rate_budget * risk.probe_allowance:
            return False
        if not 0.0 < abs(throttle) <= min(mission.creep_speed, need.max_closing_speed):
            return False
        end = 0.0 if throttle > 0.0 else math.pi
        chord = end + math.copysign(stopping, throttle) * curvature / 2
        if abs(math.remainder(chord - need.bearing, math.tau)) >= SWEEP_SECTOR:
            return False
        envelope = contract.envelope
        z_score = NormalDist().inv_cdf(1.0 - mission.eps)
        nearby = [(tau, sigma, source) for bearing, tau, sigma, source in zip(
            envelope.bearings, envelope.tau, envelope.sigma, envelope.provenance, strict=True,
        ) if abs(math.remainder(bearing - chord, math.tau)) <= SWEEP_SECTOR]
        return any(source == "abstain" for _, _, source in nearby) and all(
            source == "abstain" or tau - z_score * sigma >= stopping + self.margin
            for tau, sigma, source in nearby
        )

    def _without_candidate(self, context: DecisionFrameContext, candidates: tuple[ActionProposal, ...]) -> ActionPlan:
        assert context.shared_memory is not None
        FILTER.write(context.shared_memory, FilterOutcome(context.frame_index, "no_candidate", None, None,
                                                          "no active candidate"))
        return self._idle(context, candidates)

    def _idle(self, context: DecisionFrameContext, candidates: tuple[ActionProposal, ...]) -> ActionPlan:
        return ActionPlan(frame_id=context.frame_id, timestamp_ms=context.timestamp_ms, status="idle",
                          candidates=candidates, selector_id=self.plugin_id)
