"""Attribute free cells behind the first physical wall to their source scans."""

from __future__ import annotations

import json
import math
from collections import Counter
from dataclasses import dataclass
from typing import TextIO

import numpy as np

from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import VIEW_RANGE, KeyframeTopometricSlam
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.motion import Pose, rotation
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.parallax import FLAT, PRIOR, VERIFIED
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe.raster import (
    CAPPED, FLOOR, FLOOR_RAY, MISSING, RAY, Columns, Scan, endpoints, ray_angles,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics
from scripts.spatial_benchmark.truth import Trajectory, world_point

LABELS = {MISSING: "MISSING", FLAT: "FLAT", PRIOR: "PRIOR", VERIFIED: "VERIFIED", FLOOR: "FLOOR", CAPPED: "CAPPED"}
CAUSES = ("visible", "flat_extension", "cap_overshoot", "range_or_raster", "pose", "reprojection")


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
    height: float, optics: Optics,
) -> tuple[np.ndarray, np.ndarray]:
    """Trace each floor contribution back through its ray and the two acquisition poses."""
    cells = _floor_cells(grid, scan, pose, height=height, optics=optics)
    points = (np.column_stack(np.unravel_index(cells, grid.shape)) - np.array(grid.shape) / 2 + 0.5) * grid.resolution
    return cells, _occlusion_causes(trajectory, pose, acquisition, points, margin=grid.resolution * math.sqrt(0.5))


def _floor_cells(grid: g.FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics) -> np.ndarray:
    """Find this scan's cells with a negative parallax likelihood."""
    raw = np.frombuffer(scan.rays, dtype=RAY)
    ends = endpoints(scan, height, optics, far=VIEW_RANGE)
    floor = np.frombuffer(scan.floor_rays, dtype=FLOOR_RAY)
    bearing, elevation = ray_angles(floor, scan.floor_optics, optics)
    distance = height / np.maximum(np.tan(elevation), 1e-6)
    use_floor = (elevation > 0) & (distance <= VIEW_RANGE) & (floor["odds"] < 0)
    marks = ends.points[raw["odds"][ends.indices] < 0]
    patches = np.column_stack((np.cos(bearing[use_floor]), np.sin(bearing[use_floor]))) * distance[use_floor, None]
    xy = pose.points(np.concatenate((marks, patches)))
    i, j, inside = grid.cells(*xy.T)
    return np.unique(np.ravel_multi_index((i[inside], j[inside]), grid.shape))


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
        belief = self.belief_raster(state)
        free = belief.observed == g.FREE
        leaks = free & (self.votes[0] == 0)
        counts = {cause: int((leaks & (votes > 0)).sum())
                  for cause, votes in zip(CAUSES[1:], self.votes[1:], strict=True)}
        walls = [row for row in self.rows if row["true_wall_tau"] is not None and row["true_wall_tau"] <= VIEW_RANGE]
        flat_walls = sum(row["label"] == "FLAT" for row in walls)
        excess = [row["flat_past_wall_tau"] for row in walls if row["flat_past_wall_tau"] > 0]
        self.flat_excess.extend(excess)
        counts["footprint_only_in_wall"] = int((leaks & self.solid & (self.votes[1:] == 0).all(axis=0)).sum())
        self.totals.update(counts)
        counts.update(columns=len(self.rows), true_wall_columns=len(walls), flat_wall_columns=flat_walls,
                      flat_extensions=len(excess), unexplained_scan_free=int((leaks & (self.votes[1:] > 0).any(axis=0)).sum()))
        self.totals.update({key: counts[key] for key in
                            ("columns", "true_wall_columns", "flat_wall_columns", "flat_extensions", "unexplained_scan_free")})
        self.trace.write(json.dumps({"decision": inputs.frame_index, "counts": counts, "columns": self.rows}) + "\n")
        return state, estimate

    def _update_votes(self, state) -> None:
        retained = {scan.tick: (scan, place.pose.compose(scan.pose))
                    for place in state.places for scan in place.scans if scan.rays}
        active = retained if state.height is not None else {}
        for tick, (signature, cells, causes) in tuple(self.cached.items()):
            if tick not in active or signature != (*active[tick], state.height, state.optics):
                self.votes.reshape(len(CAUSES), -1)[causes, cells] -= 1
                del self.cached[tick]
        for tick, (scan, pose) in active.items():
            if tick not in self.cached:
                cells, causes = cell_causes(self.grid, self.trajectory, scan, pose, self.acquisitions[tick],
                                            height=state.height, optics=state.optics)
                self.votes.reshape(len(CAUSES), -1)[causes, cells] += 1
                self.cached[tick] = ((scan, pose, state.height, state.optics), cells, causes)
        self.acquisitions = {tick: item for tick, item in self.acquisitions.items() if tick in retained}

    def summary(self) -> dict:
        return {**self.totals, "flat_extension_tau_sum": sum(self.flat_excess),
                "flat_extension_tau_max": max(self.flat_excess, default=0.0)}
