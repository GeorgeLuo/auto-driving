"""Recovery: a bounded escape ladder for contacts and stalls, and the safe-hold sweep.

An episode opens when the mission enters recover. It climbs four rungs in
order: back off, back off then turn away, wiggle free, retrace to the last
safe place. No (rung, heading sector) pair is tried twice in an episode. The
episode recovers once a rung completes with clear space ahead and no new
contact. It escalates after ``n_max`` attempts or ``t_rec_max_ticks`` and then
blames the mission's target, blacklisting it with exponential back-off. The
outcome is published every tick at ``proposal.recovery``. In safe hold the
plugin sweeps a minimum-radius arc at creep speed while the mission waits for
clearance to return.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from statistics import NormalDist

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import SpatialContract
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import (
    MARGIN,
    Driving,
    arcs,
    command,
    drive_toward,
    lower_bound,
    moving_direction,
    steering_for_curvature,
    sweep_command,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.proposals import drive, inactive
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION, RECOVERY
from implementations.decision_cycle.proposal.shared.traversal_strategy.routes import route
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import (
    UNRESOLVED_AFTER,
    legacy_retirement,
)
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import (
    Mission,
    RecoveryOutcome,
    Rung,
)

HOLD_KEY = "proposal.recovery.hold"
EPISODE_KEY = "proposal.recovery.episode"
RUNGS: tuple[Rung, ...] = ("back_off", "back_off_turn", "unwedge", "retrace")
CLEAR_AHEAD = 0.2  # action-seconds of clearance ahead that ends an episode
WIGGLE_TICKS = 6


@dataclass(frozen=True)
class HoldState:
    """Keep the same turn direction for a continuous clearance sweep."""

    side: int


@dataclass(frozen=True)
class Episode:
    episode_id: str
    started: int
    rung: int
    rung_started: int
    rung_from: tuple[float, float]  # where the rung started, frame of place 0
    sector: int
    tried: frozenset[tuple[int, int]]
    attempts: int
    contact_bearing: float | None
    retreat: int
    status: str = "running"


class Recovery:
    plugin_id = "recovery"

    def __init__(self, *, back_off_tau: float = 0.2, t_bl_ticks: int = 60, n_sectors: int = 8, n_max: int = 6,
                 t_rec_max_ticks: int = 150, rung_ticks: int = 36, creep: float = 0.3) -> None:
        self.back_off_tau = back_off_tau
        self.t_bl_ticks = t_bl_ticks
        self.n_sectors = n_sectors
        self.n_max = n_max
        self.t_rec_max_ticks = t_rec_max_ticks
        self.rung_ticks = rung_ticks
        self.creep = creep
        self.driving = Driving(cruise=creep, reverse_cruise=creep)

    def propose(self, context: DecisionFrameContext) -> ActionProposal:
        shared_memory = context.shared_memory
        contract, mission = SEAM.read(shared_memory), MISSION.read(shared_memory)
        held = None if shared_memory is None else shared_memory.get(EPISODE_KEY)
        episode = held if isinstance(held, Episode) else None
        if shared_memory is not None and (mission is None or mission.phase != "safe_hold"):
            shared_memory.pop(HOLD_KEY, None)
        if shared_memory is None or contract is None or mission is None or contract.origin_fix is None:
            return inactive(self.plugin_id, context, "no contract")
        if mission.phase == "safe_hold":
            hold = shared_memory.get(HOLD_KEY)
            if not isinstance(hold, HoldState):
                hold = HoldState(self._sweep_side(contract, mission))
                shared_memory[HOLD_KEY] = hold
            return drive(self.plugin_id, context, self._sweep(contract, mission, side=hold.side),
                         "safe hold: sweep", confidence=0.5)
        if mission.phase != "recover":
            if episode is not None:
                shared_memory.pop(EPISODE_KEY)
            return inactive(self.plugin_id, context, "no episode")
        tick = context.frame_index
        if episode is None or episode.status != "running":
            episode = self._open(contract, tick, moving_direction(shared_memory))
        verdict = FILTER.read(shared_memory)
        blocked = (verdict is not None and verdict.frame_index == tick - 1 and tick > episode.rung_started
                   and verdict.status in ("rejected", "no_candidate"))
        episode = self._advance(episode, contract, tick, eps=mission.eps, blocked=blocked)
        shared_memory[EPISODE_KEY] = episode
        RECOVERY.write(shared_memory, self._outcome(episode, contract, mission, tick))
        if episode.status != "running":
            return inactive(self.plugin_id, context, f"episode {episode.status}")
        command = self._rung_command(episode, contract, mission, tick)
        if command is None:
            return inactive(self.plugin_id, context, f"{RUNGS[episode.rung]}: no clear motion")
        return drive(self.plugin_id, context, command, f"recover: {RUNGS[episode.rung]}", confidence=0.6)

    def _open(self, contract: SpatialContract, tick: int, moving: int) -> Episode:
        fix = contract.origin_fix
        assert fix is not None
        bearings = [event.bearing for event in contract.contact_events if event.bearing is not None]
        sector = self._sector(fix.heading)
        bearing = bearings[-1] if bearings else None
        retreat = (-1 if math.cos(bearing) >= 0 else 1) if bearing is not None else -(moving or 1)
        return Episode(f"episode-{tick}", tick, 0, tick, (fix.x, fix.z), sector, frozenset({(0, sector)}), 1,
                       bearing, retreat)

    def _sector(self, heading: float) -> int:
        return int((heading % math.tau) / math.tau * self.n_sectors) % self.n_sectors

    def _advance(self, episode: Episode, contract: SpatialContract, tick: int, *, eps: float, blocked: bool) -> Episode:
        fix = contract.origin_fix
        assert fix is not None
        if tick - episode.started > self.t_rec_max_ticks:
            return replace(episode, status="escalated")
        completed = self._rung_completed(episode, contract, (fix.x, fix.z), tick)
        timed_out = tick - episode.rung_started > self.rung_ticks
        if not (completed or timed_out or blocked):
            return episode
        touched = any(event.tick > episode.rung_started for event in contract.contact_events)
        z_score = NormalDist().inv_cdf(1.0 - eps)
        clear = max(lower_bound(contract.envelope, bearing, z_score) for bearing in (0.0, math.pi))
        if completed and not timed_out and not blocked and not touched and clear >= CLEAR_AHEAD:
            return replace(episode, status="recovered")
        sector = self._sector(fix.heading)
        following = next(((rung, sector) for rung in range(len(RUNGS)) if (rung, sector) not in episode.tried), None)
        if following is None or episode.attempts >= self.n_max:
            return replace(episode, status="escalated")
        return replace(episode, rung=following[0], rung_started=tick, rung_from=(fix.x, fix.z),
                       sector=sector, tried=episode.tried | {following}, attempts=episode.attempts + 1)

    def _rung_completed(self, episode: Episode, contract: SpatialContract, point: tuple[float, float], tick: int) -> bool:
        rung = RUNGS[episode.rung]
        if rung == "back_off_turn":
            return tick - episode.rung_started >= self.rung_ticks
        if rung == "retrace":
            safe = next((place for place in contract.graph.places
                         if place.place_id == contract.graph.last_safe_place), None)
            return safe is not None and math.dist(point, (safe.x, safe.z)) <= self.driving.position_tolerance
        return math.dist(point, episode.rung_from) >= self.back_off_tau

    def _rung_command(self, episode: Episode, contract: SpatialContract, mission: Mission,
                      tick: int) -> ProposedVehicleCommand | None:
        rung = RUNGS[episode.rung]
        away = 1.0 if (episode.contact_bearing or 0.0) >= 0 else -1.0  # forward steering away from the contact
        if rung == "back_off":
            steering = 0.0 if contract.kinematics is None else steering_for_curvature(0.0, contract.kinematics)
            return ProposedVehicleCommand(steering=steering, throttle=episode.retreat * self.creep)
        if rung == "back_off_turn":
            reversing = tick - episode.rung_started < self.rung_ticks // 2
            if reversing:
                return ProposedVehicleCommand(steering=-away, throttle=-self.creep)
            return ProposedVehicleCommand(steering=away, throttle=self.creep)
        if rung == "unwedge":
            phase = ((tick - episode.rung_started) // WIGGLE_TICKS) % 2
            return ProposedVehicleCommand(steering=1.0 if phase else -1.0, throttle=self.creep if phase else -self.creep)
        goal = self._last_safe_point(contract)
        return None if goal is None else drive_toward(contract, goal, self.driving, eps=mission.eps)

    def _last_safe_point(self, contract: SpatialContract) -> tuple[float, float] | None:
        graph = contract.graph
        places = {place.place_id: place for place in graph.places}
        if graph.last_safe_place:
            path = route(graph, graph.current_place, graph.last_safe_place) if graph.current_place else []
            path = path or [graph.last_safe_place]
            target = places.get(path[1] if len(path) > 1 else path[0])
            if target is not None:
                return target.x, target.z
        return None

    def _outcome(self, episode: Episode, contract: SpatialContract, mission: Mission, tick: int) -> RecoveryOutcome:
        blamed = mission.target if episode.status == "escalated" else None
        failures = next((frontier.failed_attempts for frontier in contract.graph.frontiers
                         if frontier.frontier_id == blamed), 0)
        # The old horizon is the exponent cap. A longer per-viewpoint search must not mint
        # a back-off that grows with the map. At or below the horizon the value is unchanged.
        exponent = failures if legacy_retirement(tick) else min(failures, UNRESOLVED_AFTER)
        return RecoveryOutcome(
            episode_id=episode.episode_id, status=episode.status,  # pyright: ignore[reportArgumentType]
            rung=RUNGS[episode.rung], attempts=episode.attempts, blamed=blamed,
            blacklist_until=None if blamed is None else tick + self.t_bl_ticks * 2 ** exponent,
        )

    @staticmethod
    def _sweep_side(contract: SpatialContract, mission: Mission) -> int:
        z_score = NormalDist().inv_cdf(1.0 - mission.eps)
        left = lower_bound(contract.envelope, math.pi / 2, z_score)
        right = lower_bound(contract.envelope, -math.pi / 2, z_score)
        return 1 if left >= right else -1

    def _sweep(self, contract: SpatialContract, mission: Mission, *, side: int) -> ProposedVehicleCommand:
        """A minimum-radius arc at creep speed toward the more open side, backing up when blocked ahead."""
        kinematics = contract.kinematics
        if kinematics is None:
            return ProposedVehicleCommand(steering=0.0, throttle=0.0)
        if mission.serving is not None:
            probe = sweep_command(contract, mission.serving, goal=None, creep=mission.creep_speed)
            direction = 1 if probe.throttle > 0 else -1
            # A probe that goes straight still has to turn toward the open side.
            return replace(probe, steering=-direction * side * max(abs(probe.steering), 1.0))
        z_score = NormalDist().inv_cdf(1.0 - mission.eps)
        candidates = arcs(kinematics, contract.envelope, horizon=0.3, count=5,
                          z_score=z_score, reverse=True, margin=MARGIN)
        sweep = max(candidates, key=lambda arc: (arc.travel > 0.0, side * arc.end[2], arc.travel))
        return command(sweep, kinematics, mission.creep_speed if sweep.travel > 0.0 else 0.0)
