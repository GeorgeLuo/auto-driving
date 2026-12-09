"""Rasterize and ray cast against the benchmark scene in world metres.

The truth grid covers the map rectangle. The evaluator applies the simulator's
edge constraint separately from the boxes that collide or occlude.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import (
    FloorGrid,
    GridView,
    first_stop,
    ray_cells,
    visible_cells,
    wavefront,
    within_radius,
)
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Scene

VIEW_RANGE = 3.0  # action-seconds the oracle camera maps


def floor_grid(scene: Scene) -> FloorGrid:
    return FloorGrid(scene.columns, scene.rows)


def rasterize(scene: Scene, grid: FloorGrid, *, colliding_only: bool) -> np.ndarray:
    """Cells any part of a box covers: collision boxes only, or every box for occlusion.

    Counting a cell only when its centre is inside would thin a 0.14 m wall
    to two 0.05 m cells, and clearance measured from those cells would let
    the footprint graze the wall's true face. A cell counts when its square,
    projected on the box's axes, overlaps the box, which errs toward covered.
    """
    xs, zs = grid.centres()
    covered = np.zeros(grid.shape, bool)
    half = grid.resolution / 2
    for box in scene.boxes:
        if colliding_only and not box.collides:
            continue
        dx, dz = xs - box.x, zs - box.z
        cos, sin = math.cos(box.rotation), math.sin(box.rotation)
        local_x, local_z = dx * cos - dz * sin, dx * sin + dz * cos
        reach = half * (abs(cos) + abs(sin))
        covered |= (np.abs(local_x) <= box.width / 2 + reach) & (np.abs(local_z) <= box.depth / 2 + reach)
    return covered


def inside_edges(grid: FloorGrid, radius: float) -> np.ndarray:
    """Cells where the disk stays inside the map rectangle, as the simulator's bounds require."""
    xs, zs = grid.centres()
    return (np.abs(xs) <= grid.columns / 2 - radius) & (np.abs(zs) <= grid.rows / 2 - radius)


def reachable_floor(scene: Scene, grid: FloorGrid, origin: SimPose) -> np.ndarray:
    colliders = rasterize(scene, grid, colliding_only=True)
    standable = ~within_radius(colliders, scene.radius) & inside_edges(grid, scene.radius)
    return np.isfinite(wavefront(standable, grid.cell(origin.x, origin.z), grid.resolution))


def camera_view(scene: Scene, max_range: float) -> GridView:
    """Use the native camera's rectified frustum and the benchmark mapping range."""
    near = scene.camera_height / math.tan(scene.camera_pitch + scene.vertical_fov / 2)
    return GridView(scene.horizontal_fov, near, max_range)


def visible(scene: Scene, grid: FloorGrid, occluders: np.ndarray, pose: SimPose,
            max_range: float) -> tuple[np.ndarray, np.ndarray]:
    return visible_cells(grid, occluders, camera_view(scene, max_range), x=pose.x, z=pose.z, heading=pose.heading)


@dataclass(frozen=True)
class OracleCamera:
    """Ray cast against scene truth and hand SLAM only the floor and walls in view."""

    scene: Scene
    grid: FloorGrid
    occluders: np.ndarray

    @classmethod
    def from_scene(cls, scene: Scene, grid: FloorGrid) -> OracleCamera:
        return cls(scene, grid, rasterize(scene, grid, colliding_only=False))

    def observe(self, pose: SimPose, max_range: float) -> tuple[np.ndarray, np.ndarray]:
        return visible(self.scene, self.grid, self.occluders, pose, max_range)

    def boundary_ranges(self, pose: SimPose, bearings: np.ndarray, max_range: float) -> tuple[np.ndarray, np.ndarray]:
        """Range to the first occluder or floor-rectangle exit, and a hit mask.

        ``first_stop`` already indexes the first occluder or the first sample
        that leaves the floor grid. Leaving the grid is a hit. The simulator
        stops the disk on the map rectangle (``vehicle.cpp`` ``contact_fraction``,
        axes at ``columns/2 - radius`` and ``rows/2 - radius``), and
        ``truth.contact_point`` places that obstacle on the rectangle edge at
        ``±columns/2``, ``±rows/2``. The range is the existing half-cell sample
        where the ray is first outside that rectangle. No map-specific distance
        is added.
        """
        samples, cells = ray_cells(self.grid, pose.x, pose.z, pose.heading - bearings, max_range)
        first = first_stop(self.occluders, cells)
        sample = np.minimum(first, samples.size - 1)
        rows = np.arange(bearings.size)
        i, j, inside = cells
        on_grid = inside[rows, sample]
        occluder_hit = on_grid & self.occluders[i[rows, sample], j[rows, sample]]
        exited = ~on_grid
        hit = (first < samples.size) & (occluder_hit | exited)
        return np.where(hit, samples[sample], max_range), hit
