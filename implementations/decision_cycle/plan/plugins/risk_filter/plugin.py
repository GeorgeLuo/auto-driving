"""Risk filter: bounds the speed of the candidate the mission put in charge.

The bound is the spec's closed form. The body must be able to stop inside the
lower clearance bound of every bearing it sweeps while stopping, so
v_max = (tau_lb - margin) / (lag + horizon) when braking is immediate. The
lower bound uses the mission's per-decision contact budget, and the creep
speed is an always-admissible floor. A command within the cap passes as a
selected plan and a faster one is slowed in a composed plan. When even the
mean clearance is gone the plan idles and the verdict is a rejection, which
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
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import lower_bound
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission


@dataclass(frozen=True)
class Verdict:
    status: FilterStatus
    throttle: float
    barrier: float | None
    reason: str


class RiskFilter:
    plugin_id = "risk_filter"

    def __init__(self, *, margin: float = 0.02, horizon_s: float = 0.1, sector_deg: float = 10.0) -> None:
        self.margin = margin  # action-seconds kept between the stopped body and a boundary
        self.horizon_s = horizon_s  # seconds until the next decision can change the command
        self.sector = math.radians(sector_deg)  # bearings checked either side of the swept heading

    def plan(self, context: DecisionFrameContext, candidates: tuple[ActionProposal, ...]) -> ActionPlan:
        shared_memory = context.shared_memory
        contract, mission = SEAM.read(shared_memory), MISSION.read(shared_memory)
        active = next((candidate for candidate in candidates if mission is not None
                       and candidate.plugin_id == mission.active_plugin and candidate.is_active(context.frame_id)),
                      None)
        if shared_memory is None:
            return self._idle(context, candidates)
        if contract is None or mission is None or active is None or active.command is None:
            FILTER.write(shared_memory, FilterOutcome(context.frame_index, "no_candidate", None, None,
                                                      "no active candidate"))
            return self._idle(context, candidates)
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
        if abs(command.throttle) < 1e-9 or kinematics is None:
            return Verdict("feasible", command.throttle, None, "no motion")
        direction = 1.0 if command.throttle > 0 else -1.0
        offset = command.steering - kinematics.trim
        curvature = -offset * (kinematics.yaw_rate_left if offset <= 0 else kinematics.yaw_rate_right)
        reaction = kinematics.lag + self.horizon_s
        stopping = abs(command.throttle) * reaction
        base = 0.0 if direction > 0 else math.pi
        turn = curvature * stopping * direction
        low, high = base + min(0.0, turn) - self.sector, base + max(0.0, turn) + self.sector
        bearings = [low + (high - low) * index / 8 for index in range(9)]
        z_score = NormalDist().inv_cdf(1.0 - mission.eps)
        bound = min(lower_bound(contract.envelope, bearing, z_score) for bearing in bearings)
        mean = min(lower_bound(contract.envelope, bearing, 0.0) for bearing in bearings)
        barrier = bound - stopping - self.margin
        if mean - self.margin <= 0.0:
            return Verdict("rejected", 0.0, barrier, "no clearance to move")
        cap = max(mission.creep_speed, min(1.0, (bound - self.margin) / reaction))
        if abs(command.throttle) <= cap:
            return Verdict("feasible", command.throttle, barrier, "within the speed cap")
        return Verdict("filtered", direction * cap, barrier, f"capped at {cap:.2f}")

    def _idle(self, context: DecisionFrameContext, candidates: tuple[ActionProposal, ...]) -> ActionPlan:
        return ActionPlan(frame_id=context.frame_id, timestamp_ms=context.timestamp_ms, status="idle",
                          candidates=candidates, selector_id=self.plugin_id)
