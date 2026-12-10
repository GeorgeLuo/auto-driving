"""Mission phase machine: names the proposal plugin in charge each tick.

Select it first in the proposal step. It reads the spatial contract, the
plan's filter verdict and the recovery outcome from the previous tick, keeps
its phase under ``proposal.mission_fsm.state``, and publishes ``Mission``.
Its own candidate is always inactive.
"""

from __future__ import annotations

from dataclasses import fields

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import (
    EXPLORING,
    IN_CHARGE,
    MissionConfig,
    PhaseState,
    advance,
    survey_need,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, REACQUIRE, RECOVERY
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission

STATE_KEY = "proposal.mission_fsm.state"


class MissionFsm:
    plugin_id = "mission_fsm"

    def __init__(self, **config: object) -> None:
        known = {item.name for item in fields(MissionConfig)}
        unknown = sorted(set(config) - known)
        if unknown:
            raise TypeError(f"unknown mission_fsm config: {', '.join(unknown)}")
        self.config = MissionConfig(**config)  # pyright: ignore[reportArgumentType]

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        shared_memory = context.shared_memory
        contract = SEAM.read(shared_memory)
        if shared_memory is None or contract is None:
            return inactive(self.plugin_id, context, "no spatial contract yet")
        held = shared_memory.get(STATE_KEY)
        previous = held if isinstance(held, PhaseState) else PhaseState()
        state = advance(previous, contract, FILTER.read(shared_memory), RECOVERY.read(shared_memory), self.config,
                        tick=context.frame_index, reacquire=REACQUIRE.read(shared_memory))
        shared_memory[STATE_KEY] = state
        homing = state.phase in ("home", "dock", "stop")
        exploring = state.phase in EXPLORING or (state.phase in ("recover", "safe_hold") and state.resume in EXPLORING)
        # Keep the neutral handoff from recovery to exploration. The mission
        # can name the next target now, before memory accounts for the failure.
        handoff = previous.phase == "recover" and state.phase in EXPLORING
        MISSION.write(shared_memory, Mission(
            frame_index=context.frame_index, phase=state.phase, active_plugin=None if handoff else IN_CHARGE[state.phase],
            target=state.target if exploring else None,
            serving=survey_need(state, contract) if state.phase in ("cold_start", "epistemic_probe", "safe_hold")
            or (homing and state.idle) else None,
            eps=state.risk_eps(self.config), creep_speed=self.config.creep_speed,
            abandoned=state.abandoned, abandon_kind=state.abandon_kind,
        ))
        return inactive(self.plugin_id, context, f"phase {state.phase}")
