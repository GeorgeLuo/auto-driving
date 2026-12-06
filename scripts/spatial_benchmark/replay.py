"""Feed the driving and shadow SLAM providers identical decision inputs."""

from __future__ import annotations

import json
import math
import time
from collections import Counter
from dataclasses import asdict, dataclass
from statistics import NormalDist
from typing import TextIO

import numpy as np

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import (
    VIEW_RANGE, KeyframeTopometricSlam, TopometricState,
)
from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, SpatialContract
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import MapPipeline, MapPose
from implementations.decision_cycle.memory.shared.spatial_understanding.seam import compose_spatial_contract
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig, choose_target, utility
from scripts.spatial_benchmark import geometry
from scripts.spatial_benchmark.evaluation import Layout
from scripts.spatial_benchmark.handicapped import HandicappedOracleSlam, HandicappedState
from scripts.spatial_benchmark.oracle import OracleClearanceScale, OracleSlam, SlamState
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Trajectory, relative_pose, world_point


@dataclass(frozen=True)
class ReplayState:
    """Keep independent histories on the driving provider's trajectory."""

    oracle: SlamState | HandicappedState
    keyframe: TopometricState


class _TimedKeyframeSlam(KeyframeTopometricSlam):
    def __init__(self, *, footprint_radius: float) -> None:
        super().__init__(footprint_radius=footprint_radius, frame_end_delivery=True)
        self.polar_ms: list[float] = []

    def _envelope(self, state: TopometricState, current=None):
        started = time.perf_counter()
        result = super()._envelope(state, current)
        self.polar_ms.append((time.perf_counter() - started) * 1000)
        return result


class ReplaySlam:
    """Run the shadow provider before applying the driver's command."""

    def __init__(
        self, oracle: OracleSlam, trajectory: Trajectory, layout: Layout | None, trace: TextIO, *,
        keyframe: KeyframeTopometricSlam | None = None,
    ) -> None:
        self.oracle = oracle
        self.keyframe_drives = keyframe is not None
        self.trajectory = trajectory
        self.trace = trace
        scene = trajectory.scene
        self.keyframe = keyframe or _TimedKeyframeSlam(footprint_radius=scene.action_seconds(scene.radius))
        self.reference_kind = "handicapped" if isinstance(oracle, HandicappedOracleSlam) else "oracle"
        self.mapper = MapPipeline(self.keyframe.grid, MapPose(0, 0, 0), view=g.GridView(scene.horizontal_fov, 0, VIEW_RANGE),
                                  full_speed=1.0, radius=self.keyframe.radius,
                                  turn_radius=scene.action_seconds(scene.turn_radius))
        self.config = MissionConfig()
        self.z = NormalDist().inv_cdf(1 - self.config.eps_explore)
        self.truth_grid = geometry.floor_grid(scene)
        self.truth_reachable = geometry.reachable_floor(scene, self.truth_grid, trajectory.origin)
        self.doors = self._door_samples(layout)
        self.first_seen = {}
        self.first_standable = {}
        self.oracle_first_standable = {}
        self.counts = Counter()
        self.provenance = {"oracle": Counter(), "keyframe": Counter()}
        self.deltas = []

    def update(self, state, inputs, *, calibration, contacts, clearance):
        """Send the same typed inputs, applied controls, calibration and contacts to both providers."""
        upstream = {"calibration": calibration, "contacts": contacts, "clearance": clearance}
        oracle, reference = self.oracle.update(None if state is None else state.oracle, inputs, **upstream)
        keyframe, shadow = self.keyframe.update(None if state is None else state.keyframe, inputs, **upstream)
        # The host's current conformal quantile scales the seam, whereas SLAM
        # just consumed the previous tick's quantile.
        _, scale = OracleClearanceScale().update(None, inputs, slam=reference, contacts=contacts)
        common = {"frame_index": inputs.frame_index, "timestamp_ms": inputs.timestamp_ms,
                  "contacts": contacts, "calibration": calibration, "clearance": scale}
        oracle_contract = compose_spatial_contract(slam=reference, **common)
        keyframe_contract = compose_spatial_contract(slam=shadow, **common)
        state = ReplayState(oracle, keyframe)
        self._record(inputs, state, oracle_contract, keyframe_contract)
        return state, shadow if self.keyframe_drives else reference

    def belief_raster(self, state: ReplayState) -> g.BeliefRaster:
        """Render the belief that actually drove the trial."""
        if self.keyframe_drives:
            return self.keyframe.belief_raster(state.keyframe)
        return self.oracle.belief_raster(state.oracle)

    def _record(self, inputs, state: ReplayState, oracle: SpatialContract, keyframe: SpatialContract) -> None:
        tick = inputs.frame_index
        comparison = compare_envelopes(oracle.envelope, keyframe.envelope, self.z)
        summary = {name: dict(Counter(row[f"{name}_source"] for row in comparison)) for name in self.provenance}
        for name, counts in summary.items():
            self.provenance[name].update(counts)
        self.deltas.extend((row["delta_tau"], row["delta_lower"]) for row in comparison)
        standable, reach = self._keyframe_footprint(state.keyframe)
        doors = self._record_doors(tick, self._oracle_observed(state.oracle), standable, self._oracle_footprint(state.oracle))
        oracle_frontiers = self._frontiers(oracle, self.oracle.grid, None)
        keyframe_frontiers = self._frontiers(keyframe, self.keyframe.grid, reach)
        for prefix, counts in (("oracle", oracle_frontiers), ("keyframe", keyframe_frontiers)):
            self.counts.update({f"{prefix}_{key}": value for key, value in counts.items()})
        a, b = (target_view(contract, self.config, tick) for contract in (oracle, keyframe))
        same = same_view(a, b, self.config)
        self.counts.update(decisions=1, target_differs=int(not same), oracle_only=int(a is not None and b is None),
                           keyframe_only=int(b is not None and a is None), both_target=int(a is not None and b is not None))
        self.trace.write(json.dumps(
            {"decision": tick, "timestamp_ms": inputs.timestamp_ms,
             "true_pose": self.trajectory.relative(self.trajectory.latest.pose), "estimated_pose": asdict(state.keyframe.pose),
             "driver": self.driver, "reference": self.reference_kind,
             "origin_fixes": {kind: None if contract.origin_fix is None else asdict(contract.origin_fix)
                              for kind, contract in (("oracle", oracle), ("keyframe", keyframe))},
             "applied_controls": [asdict(app) for app in inputs.controls or ()], "envelope": comparison,
             "provenance": summary, "oracle_frontiers": oracle_frontiers, "keyframe_frontiers": keyframe_frontiers,
             "doorways": doors, "target": {"oracle": a, "keyframe": b, "same_view": same}},
            allow_nan=False,
        ) + "\n")

    def _keyframe_footprint(self, state: TopometricState) -> tuple[np.ndarray, np.ndarray]:
        observations = self.keyframe._project(state)
        belief = self.keyframe._belief_raster(observations)
        supported = np.where(belief.observed == g.PRIOR, g.OCCUPIED, belief.observed)
        pose = state.pose
        search, _ = self.mapper._frontier_search(
            supported, MapPose(pose.x, pose.z, pose.heading),
            traversed=observations.traversed_centres, moat=observations.wall_moat,
        )
        return search.standable, search.distance

    @property
    def driver(self) -> str:
        return "keyframe" if self.keyframe_drives else self.reference_kind

    @staticmethod
    def _oracle_observed(state: SlamState | HandicappedState) -> np.ndarray:
        return state.observed if isinstance(state, HandicappedState) else state.mapping.observed

    def _oracle_footprint(self, state: SlamState | HandicappedState) -> np.ndarray:
        supported = self._oracle_observed(state).copy()
        footprint = state.footprint_clear if isinstance(state, HandicappedState) else state.mapping.footprint_clear
        supported[(supported == g.UNKNOWN) & footprint] = g.FREE
        standable, _ = self.oracle.mapping._footprint(supported)
        return standable

    def _frontiers(self, contract: SpatialContract, grid: g.FloorGrid, reach: np.ndarray | None) -> dict:
        scene, origin = self.trajectory.scene, self.trajectory.origin
        counts = dict(total=0, open=0, outside_truth=0, unreachable=0, open_outside_truth=0, open_unreachable=0)
        for frontier in contract.graph.frontiers:
            counts["total"] += 1
            opened = frontier.status == "open"
            counts["open"] += opened
            x, z = world_point(origin, frontier.x, frontier.z, scene.full_speed)
            i, j, inside = self.truth_grid.cells(np.array([x]), np.array([z]))
            outside = not (inside[0] and self.truth_reachable[i[0], j[0]])
            if reach is None:
                unreachable = frontier.status == "unreachable"
            else:
                i, j, inside = grid.cells(np.array([frontier.x]), np.array([frontier.z]))
                unreachable = not (inside[0] and np.isfinite(reach[i[0], j[0]]))
            counts["outside_truth"] += outside
            counts["open_outside_truth"] += opened and outside
            counts["unreachable"] += unreachable
            counts["open_unreachable"] += opened and unreachable
        return counts

    def _door_samples(self, layout: Layout | None) -> dict:
        scene, origin = self.trajectory.scene, self.trajectory.origin
        doors = {}
        pitch = min(self.oracle.grid.resolution, self.keyframe.grid.resolution * scene.full_speed) / 2
        for name, points in doorway_points(layout, self.truth_grid, self.truth_reachable, pitch).items():
            ox, oz, _ = self.oracle.grid.cells(*points.T)
            local = np.array([relative_pose(origin, SimPose(0, x, z, 0), scene.full_speed)[:2] for x, z in points])
            i, j, inside = self.keyframe.grid.cells(*local.reshape(-1, 2).T)
            doors[name] = ((ox, oz), (i[inside], j[inside]))
        return doors

    def _record_doors(self, tick: int, observed: np.ndarray, standable: np.ndarray, oracle_standable: np.ndarray) -> dict:
        result = {}
        for name, (oracle, keyframe) in self.doors.items():
            if (observed[oracle] == g.FREE).any():
                self.first_seen.setdefault(name, tick)
            seen = name in self.first_seen
            keyframe_fits = bool(standable[keyframe].any())
            oracle_fits = bool(oracle_standable[oracle].any())
            if seen and keyframe_fits:
                self.first_standable.setdefault(name, tick)
            if seen and oracle_fits:
                self.oracle_first_standable.setdefault(name, tick)
            result[name] = {"seen_by_oracle": seen, "oracle_standable": oracle_fits, "keyframe_standable": keyframe_fits}
        return result

    def summary(self) -> dict:
        deltas = np.array(self.deltas)
        envelope = {}
        for i, field in enumerate(("tau", "lower")):
            values = deltas[:, i]
            envelope[field] = {"mean_delta": float(values.mean()), "median_delta": float(np.median(values)),
                               "mean_absolute_delta": float(np.abs(values).mean()),
                               "p95_absolute_delta": float(np.quantile(np.abs(values), 0.95)),
                               "shorter_fraction": float((values < 0).mean())}
        timing = np.asarray(getattr(self.keyframe, "polar_ms", ()))
        polar_ms = {"median": float(np.median(timing)), "p95": float(np.quantile(timing, 0.95)),
                    "max": float(timing.max())} if timing.size else {}
        return {"driver": self.driver, "reference": self.reference_kind, "polar_envelope_ms": polar_ms,
                "counts": dict(self.counts), "explore_z": self.z, "envelope": envelope,
                "provenance": {key: dict(value) for key, value in self.provenance.items()},
                "doorways": {name: {"first_seen": self.first_seen.get(name),
                                    "keyframe_first_standable": self.first_standable.get(name),
                                    "oracle_first_standable": self.oracle_first_standable.get(name)} for name in self.doors}}


def doorway_points(layout: Layout | None, grid: g.FloorGrid, reachable: np.ndarray, pitch: float) -> dict[str, np.ndarray]:
    """Sample the truth-reachable part of every annotated opening."""
    doors = {}
    for door in () if layout is None else layout.doorways:
        a, b = door.segment
        points = np.linspace(a, b, 1 + math.ceil(math.dist(a, b) / pitch))
        i, j, inside = grid.cells(*points.T)
        doors[" / ".join(door.areas)] = points[inside & reachable[i, j]]
    return doors


def compare_envelopes(oracle: ClearanceEnvelope, keyframe: ClearanceEnvelope, z: float) -> list[dict]:
    """Compare nearest circular bearings, retaining both raw clearances and lower bounds."""
    if not oracle.bearings or not keyframe.bearings:
        return []
    rows = []
    for index, (angle, tau, sigma, source) in enumerate(
        zip(oracle.bearings, oracle.tau, oracle.sigma, oracle.provenance, strict=True)
    ):
        i = min(range(len(keyframe.bearings)), key=lambda k: abs(math.remainder(angle - keyframe.bearings[k], math.tau)))
        other_tau = keyframe.tau[i]
        lower, other_lower = tau - z * sigma, other_tau - z * keyframe.sigma[i]
        rows.append({"bearing": angle, "keyframe_bearing": keyframe.bearings[i], "oracle_tau": tau,
                     "keyframe_tau": other_tau, "oracle_lower": lower, "keyframe_lower": other_lower,
                     "delta_tau": other_tau - tau, "delta_lower": other_lower - lower,
                     "oracle_zero_parallax": bool(oracle.zero_parallax and oracle.zero_parallax[index]),
                     "keyframe_zero_parallax": bool(keyframe.zero_parallax and keyframe.zero_parallax[i]),
                     "oracle_source": source, "keyframe_source": keyframe.provenance[i]})
    return rows


def target_view(contract: SpatialContract, config: MissionConfig, tick: int) -> dict | None:
    """Evaluate the strategy's ranking without hysteresis from either frontier namespace."""
    selected = choose_target(contract, None, config, tick)
    if selected is None:
        return None
    frontier = next(item for item in contract.graph.frontiers if item.frontier_id == selected)
    return {**asdict(frontier), "utility": utility(frontier, contract.graph.current_place, config)}


def same_view(a: dict | None, b: dict | None, config: MissionConfig) -> bool:
    """Use the mission's arrival tolerances to compare physical targets across providers."""
    if a is None or b is None:
        return a is b
    return (math.hypot(a["x"] - b["x"], a["z"] - b["z"]) <= config.arrived
            and abs(math.remainder(a["facing"] - b["facing"], math.tau)) <= config.arrived_heading)
