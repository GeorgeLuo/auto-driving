"""Attribute free cells behind the first physical wall to their source scans."""

from __future__ import annotations

import json
import math
from collections import Counter
from dataclasses import dataclass
from statistics import NormalDist
from typing import TextIO

import numpy as np

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import VIEW_RANGE, KeyframeTopometricSlam
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.envelope import (
    DIRECTIONS, OBSTACLE_PAD, _rings, floor_margins, polar_floor_mask,
)
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import Pose, rotation
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import FLAT, PRIOR, VERIFIED
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    CAPPED, FLOOR, MISSING, RAY, Columns, MappedFloor, Scan, floor_contributions,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics
from scripts.spatial_benchmark.truth import Trajectory, world_point

LABELS = {MISSING: "MISSING", FLAT: "FLAT", PRIOR: "PRIOR", VERIFIED: "VERIFIED", FLOOR: "FLOOR", CAPPED: "CAPPED"}
CAUSES = ("visible", "flat_extension", "cap_overshoot", "range_or_raster", "pose", "reprojection")
EXPLORE_Z = NormalDist().inv_cdf(1.0 - 0.05)


def wall_ranges(trajectory: Trajectory, pose: Pose, bearings: np.ndarray) -> np.ndarray:
    """First exact oriented-box face, in action-seconds, with infinity on a miss."""
    origin = trajectory.origin
    x, z = world_point(origin, pose.x, pose.z, trajectory.scene.full_speed)
    angle = origin.heading - pose.heading - bearings
    direction = np.column_stack((np.cos(angle), np.sin(angle)))
    first = np.full(len(bearings), np.inf)
    for box in trajectory.scene.boxes:
        axes = rotation(box.rotation)
        coordinates = np.array((x - box.x, z - box.z)) @ axes.T
        local = direction @ axes.T
        x_enter, x_exit = _slab(local[:, 0], coordinates[0], box.width / 2)
        z_enter, z_exit = _slab(local[:, 1], coordinates[1], box.depth / 2)
        enter = np.maximum(0, np.maximum(x_enter, z_enter))
        first = np.minimum(first, np.where(enter <= np.minimum(x_exit, z_exit), enter, np.inf))
    return first / trajectory.scene.full_speed


def _expanded_box(first: np.ndarray, local: np.ndarray, offset: np.ndarray, half: np.ndarray, radius: float) -> np.ndarray:
    # The Minkowski sum is two edge rectangles and four round corners.
    for pad in ((radius, 0), (0, radius)):
        x, z = half + pad
        x_enter, x_exit = _slab(local[:, 0], offset[0], x)
        z_enter, z_exit = _slab(local[:, 1], offset[1], z)
        enter = np.maximum(0, np.maximum(x_enter, z_enter))
        first = np.minimum(first, np.where(enter <= np.minimum(x_exit, z_exit), enter, np.inf))
    for corner in half * np.array(((-1, -1), (-1, 1), (1, -1), (1, 1))):
        delta = corner - offset
        along = local @ delta
        across = local[:, 0] * delta[1] - local[:, 1] * delta[0]
        arc = np.sqrt(np.maximum(radius**2 - across**2, 0.0))
        hit = (np.abs(across) <= radius) & (along + arc >= 0)
        first = np.minimum(first, np.where(hit, np.maximum(0.0, along - arc), np.inf))
    return first


def swept_wall_ranges(trajectory: Trajectory, bearings: np.ndarray) -> np.ndarray:
    """Raycast the actual disk centre against oriented boxes expanded by the vehicle radius."""
    scene, pose = trajectory.scene, trajectory.latest.pose
    angles = pose.heading - bearings
    directions = np.column_stack((np.cos(angles), np.sin(angles)))
    first = np.full(len(bearings), np.inf)
    origin = np.array((pose.x, pose.z))
    for box in scene.boxes:
        axes = rotation(box.rotation)
        offset = (origin - (box.x, box.z)) @ axes.T
        half = np.array((box.width, box.depth)) / 2
        first = _expanded_box(first, directions @ axes.T, offset, half, scene.radius)
    return first / scene.full_speed


def _convention_a_overshoots(envelope, trajectory: Trajectory) -> tuple[dict[str, int], list[dict[str, float | str]]]:
    """Audit monocular confidence bounds and raw contact or unknown clearance."""
    tau = np.asarray(envelope.tau)
    sigma = np.asarray(envelope.sigma)
    provenance = np.asarray(envelope.provenance)
    wall = swept_wall_ranges(trajectory, np.asarray(envelope.bearings))
    past_mean = tau > wall + OBSTACLE_PAD
    past_lower = tau - EXPLORE_Z * sigma > wall + OBSTACLE_PAD
    monocular = (provenance == "prior_only") | (provenance == "parallax_verified")
    raw_gate = ((provenance == "abstain") | (provenance == "contact_verified")) & past_mean
    lower_gate = monocular & past_lower
    gate = np.flatnonzero(raw_gate | lower_gate)
    counts = {
        "polar_abstain_contact_overshoots": int(np.count_nonzero(raw_gate)),
        "polar_monocular_lower_overshoots": int(np.count_nonzero(lower_gate)),
        "polar_monocular_mean_overshoots": int(np.count_nonzero(monocular & past_mean)),
    }
    details = [{"bearing": envelope.bearings[i], "tau": envelope.tau[i], "sigma": envelope.sigma[i],
                "truth": float(wall[i]), "provenance": envelope.provenance[i]} for i in gate]
    return counts, details


def _slab(direction: np.ndarray, coordinate: float, half: float) -> tuple[np.ndarray, np.ndarray]:
    parallel = abs(direction) < 1e-12
    safe = np.where(parallel, 1, direction)
    a, b = (-half - coordinate) / safe, (half - coordinate) / safe
    lower = np.where(parallel, 0 if abs(coordinate) <= half else np.inf, np.minimum(a, b))
    return lower, np.where(parallel, np.inf, np.maximum(a, b))


def column_rows(trajectory: Trajectory, truth: Pose, scan: Scan, columns: Columns) -> list[dict]:
    """Keep the raw range, label and extension comparable at each acquisition bearing."""
    labels = np.frombuffer(scan.rays, dtype=RAY)["kind"]
    wall = wall_ranges(trajectory, truth, columns.bearings)
    return [
        {"bearing": float(angle), "label": LABELS[kind], "true_wall_tau": float(hit) if np.isfinite(hit) else None,
         "range_tau": float(base), "extent_tau": float(base), "stop_over_cap": bool(capped),
         "flat_past_wall_tau": 0.0}
        for angle, hit, base, kind, capped in zip(columns.bearings, wall, columns.ranges, labels, columns.over_cap,
                                                 strict=True)
    ]


@dataclass(frozen=True, eq=False)
class Acquisition:
    """Remember the true and estimated acquisition poses to test reprojection separately."""

    truth: Pose
    estimated: Pose


def _relative_cells(points: np.ndarray, pose: Pose) -> tuple[np.ndarray, np.ndarray]:
    relative = (points - (pose.x, pose.z)) @ rotation(pose.heading)
    return np.arctan2(relative[:, 1], relative[:, 0]), np.linalg.norm(relative, axis=1)


def cell_causes(
    grid: g.FloorGrid, trajectory: Trajectory, scan: Scan, pose: Pose, acquisition: Acquisition, *,
    height: float, optics: Optics, scale: float = 1.0,
) -> tuple[np.ndarray, np.ndarray]:
    """Trace each floor contribution back through its ray and the two acquisition poses."""
    cells = _floor_cells(grid, scan, pose, height=height, optics=optics, scale=scale)
    points = (np.column_stack(np.unravel_index(cells, grid.shape)) - np.array(grid.shape) / 2 + 0.5) * grid.resolution
    return cells, _occlusion_causes(trajectory, pose, acquisition, points, margin=grid.resolution * math.sqrt(0.5))


def _floor_cells(
    grid: g.FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, scale: float = 1.0,
) -> np.ndarray:
    """Audit both floor sources at the same confidence and geometry used by fusion."""
    prior, _, parallax, _, _ = floor_contributions(
        grid, scan, pose, height=height, optics=optics, far=VIEW_RANGE, scale=scale,
    )
    return np.unique(np.concatenate((parallax, prior)))


def _occlusion_causes(
    trajectory: Trajectory, pose: Pose, acquisition: Acquisition, points: np.ndarray, *, margin: float,
) -> np.ndarray:
    """Resolve geometric range error before acquisition-pose or re-projection error."""
    angle, distance = _relative_cells(points, pose)
    true_angle, true_distance = _relative_cells(points, acquisition.truth)
    wall = wall_ranges(trajectory, acquisition.truth, true_angle)
    behind = true_distance > wall + margin
    local_wall = wall_ranges(trajectory, acquisition.truth, angle[behind])
    causes = np.zeros(len(points), np.uint8)
    cause = np.where(distance[behind] > local_wall + margin, 3, 4)
    if pose != acquisition.estimated:
        before = acquisition.estimated.points((points[behind] - (pose.x, pose.z)) @ rotation(pose.heading))
        old_bearing, old_distance = _relative_cells(before, acquisition.truth)
        old_wall = wall_ranges(trajectory, acquisition.truth, old_bearing)
        cause[(cause == 4) & (old_distance <= old_wall + margin)] = 5
    causes[behind] = cause
    return causes


class StreakSlam(KeyframeTopometricSlam):
    """Observe the ordinary acquisition and map without changing what the strategy receives."""

    def __init__(self, slam: KeyframeTopometricSlam, trajectory: Trajectory, trace: TextIO) -> None:
        super().__init__(footprint_radius=slam.radius, max_map_bytes=slam.max_map_bytes,
                         frame_end_delivery=slam.frame_end_delivery)
        self.trajectory = trajectory
        self.trace = trace
        self.acquisitions = {}
        self.cached = {}
        self.votes = np.zeros((len(CAUSES), *self.grid.shape), np.int32)
        self.totals = Counter()
        self.flat_excess = []
        self.rows = []
        x, z = world_point(trajectory.origin, *self.grid.centres(), trajectory.scene.full_speed)
        self.solid = np.zeros(self.grid.shape, bool)
        for box in trajectory.scene.boxes:
            c, s = math.cos(box.rotation), math.sin(box.rotation)
            dx, dz = x - box.x, z - box.z
            self.solid |= (abs(dx * c - dz * s) < box.width / 2) & (abs(dx * s + dz * c) < box.depth / 2)

    def _observe_tick(self, state, inputs, *, calibration, contacts, clearance):
        result = super()._observe_tick(state, inputs, calibration=calibration, contacts=contacts, clearance=clearance)
        state, columns, scan, _ = result
        truth = Pose(*self.trajectory.relative(self.trajectory.latest.pose))
        rows = [] if columns is None else column_rows(self.trajectory, truth, scan, columns)
        if columns is not None:
            self.acquisitions[scan.tick] = Acquisition(truth, state.pose)
        self.rows = rows
        return result

    def update(self, state, inputs, **upstream):
        self.rows = []
        state, estimate = super().update(state, inputs, **upstream)
        self._update_votes(state)
        observations = self._project(state)
        free = observations.free | observations.prior_free | observations.footprint
        leaks = free & (self.votes[0] == 0)
        counts = {cause: int((leaks & (votes > 0)).sum())
                  for cause, votes in zip(CAUSES[1:], self.votes[1:], strict=True)}
        walls = [row for row in self.rows if row["true_wall_tau"] is not None and row["true_wall_tau"] <= VIEW_RANGE]
        flat_walls = sum(row["label"] == "FLAT" for row in walls)
        excess = [row["flat_past_wall_tau"] for row in walls if row["flat_past_wall_tau"] > 0]
        self.flat_excess.extend(excess)
        counts["footprint_only_in_wall"] = int((leaks & self.solid & (self.votes[1:] == 0).all(axis=0)).sum())
        attributed = leaks & (self.votes[1:] > 0).any(axis=0)
        counts["verified_floor_leaks"] = int((attributed & observations.free).sum())
        counts["prior_floor_leaks"] = int((attributed & observations.prior_free).sum())
        overshoots, details = _convention_a_overshoots(estimate.envelope, self.trajectory)
        counts.update(overshoots)
        counts.update(self._polar_floor_leaks(state, observations))
        self.totals.update(counts)
        counts.update(columns=len(self.rows), true_wall_columns=len(walls), flat_wall_columns=flat_walls,
                      flat_extensions=len(excess), unexplained_scan_free=int(attributed.sum()))
        self.totals.update({key: counts[key] for key in
                            ("columns", "true_wall_columns", "flat_wall_columns", "flat_extensions", "unexplained_scan_free")})
        self.trace.write(json.dumps({"decision": inputs.frame_index, "counts": counts, "columns": self.rows,
                                     "polar_overshoots": details}) + "\n")
        return state, estimate

    def _polar_floor_leaks(self, state, observations) -> dict[str, int]:
        body = (DIRECTIONS[:, None, :] * _rings(VIEW_RANGE)[None, :, None]).reshape(-1, 2)
        points = state.pose.points(body)
        verified, imaged = polar_floor_mask(
            points, state.places, height=state.height, optics=state.optics, far=VIEW_RANGE, radius=self.radius,
            scale=state.prior_scale, mapped=MappedFloor(self.grid, observations), pose=state.pose,
            margins=floor_margins(state.covariance, state.reference),
        )
        x, z = world_point(self.trajectory.origin, *points.T, self.trajectory.scene.full_speed)
        solid = np.zeros(len(points), dtype=bool)
        for box in self.trajectory.scene.boxes:
            c, s = math.cos(box.rotation), math.sin(box.rotation)
            dx, dz = x - box.x, z - box.z
            solid |= (abs(dx * c - dz * s) < box.width / 2) & (abs(dx * s + dz * c) < box.depth / 2)
        return {"polar_verified_floor_leaks": int((solid & verified).sum()),
                "polar_prior_floor_leaks": int((solid & imaged & ~verified).sum())}

    def _update_votes(self, state) -> None:
        retained = {scan.tick: (scan, place.pose.compose(scan.pose))
                    for place in state.places for scan in place.scans if scan.rays}
        active = retained if state.height is not None else {}
        for tick, (signature, cells, causes) in tuple(self.cached.items()):
            if tick not in active or signature != (*active[tick], state.height, state.optics, state.prior_scale):
                self.votes.reshape(len(CAUSES), -1)[causes, cells] -= 1
                del self.cached[tick]
        for tick, (scan, pose) in active.items():
            if tick not in self.cached:
                cells, causes = cell_causes(self.grid, self.trajectory, scan, pose, self.acquisitions[tick],
                                            height=state.height, optics=state.optics, scale=state.prior_scale)
                self.votes.reshape(len(CAUSES), -1)[causes, cells] += 1
                self.cached[tick] = ((scan, pose, state.height, state.optics, state.prior_scale), cells, causes)
        self.acquisitions = {tick: item for tick, item in self.acquisitions.items() if tick in retained}

    def summary(self) -> dict:
        return {**self.totals, "flat_extension_tau_sum": sum(self.flat_excess),
                "flat_extension_tau_max": max(self.flat_excess, default=0.0)}
