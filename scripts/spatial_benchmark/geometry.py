"""Truth geometry on a floor grid, in world metres.

The grid covers the map rectangle at ``RESOLUTION``. Boxes rasterize with the
simulator's own local-frame test. "Disk" grids are about where the vehicle's
centre may stand: a cell is free for the disk when no blocked cell lies within
the collision radius and the map edge is at least that far away.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import cv2
import numpy as np

from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Scene

RESOLUTION = 0.05
UNKNOWN, FREE, OCCUPIED = -1, 0, 1
CROSS = cv2.getStructuringElement(cv2.MORPH_CROSS, (3, 3))
SQUARE = np.ones((3, 3), np.uint8)


@dataclass(frozen=True)
class FloorGrid:
    columns: float
    rows: float
    resolution: float = RESOLUTION

    @property
    def shape(self) -> tuple[int, int]:
        return math.ceil(self.columns / self.resolution), math.ceil(self.rows / self.resolution)

    def cell(self, x: float, z: float) -> tuple[int, int]:
        nx, nz = self.shape
        i = int((x + self.columns / 2) / self.resolution)
        j = int((z + self.rows / 2) / self.resolution)
        return min(max(i, 0), nx - 1), min(max(j, 0), nz - 1)

    def centre(self, i: int, j: int) -> tuple[float, float]:
        return (-self.columns / 2 + (i + 0.5) * self.resolution, -self.rows / 2 + (j + 0.5) * self.resolution)

    def centres(self) -> tuple[np.ndarray, np.ndarray]:
        nx, nz = self.shape
        xs = -self.columns / 2 + (np.arange(nx) + 0.5) * self.resolution
        zs = -self.rows / 2 + (np.arange(nz) + 0.5) * self.resolution
        return np.meshgrid(xs, zs, indexing="ij")

    def cells(self, xs: np.ndarray, zs: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Cell indices of many points, and which points fall inside the map."""
        nx, nz = self.shape
        i = np.floor((xs + self.columns / 2) / self.resolution).astype(np.int64)
        j = np.floor((zs + self.rows / 2) / self.resolution).astype(np.int64)
        inside = (i >= 0) & (i < nx) & (j >= 0) & (j < nz)
        return np.clip(i, 0, nx - 1), np.clip(j, 0, nz - 1), inside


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


def disk(radius_cells: float) -> np.ndarray:
    size = 2 * math.ceil(radius_cells) + 1
    centre = size // 2
    ys, xs = np.mgrid[:size, :size]
    return ((xs - centre) ** 2 + (ys - centre) ** 2 <= radius_cells ** 2).astype(np.uint8)


def within_radius(mask: np.ndarray, radius: float, resolution: float = RESOLUTION) -> np.ndarray:
    """Cells within ``radius`` metres of any cell of ``mask``."""
    if not mask.any():
        return np.zeros(mask.shape, bool)
    return cv2.dilate(mask.astype(np.uint8), disk(radius / resolution)).astype(bool)


def inside_edges(grid: FloorGrid, radius: float) -> np.ndarray:
    """Cells where the disk stays inside the map rectangle, as the simulator's bounds require."""
    xs, zs = grid.centres()
    return (np.abs(xs) <= grid.columns / 2 - radius) & (np.abs(zs) <= grid.rows / 2 - radius)


def wavefront(free: np.ndarray, seed: tuple[int, int], resolution: float = RESOLUTION) -> np.ndarray:
    """Path length in metres from ``seed`` through ``free`` cells, inf where unreachable.

    Alternating cross and square growth approximates Euclidean path length (an
    octagonal metric, within about 8%).
    """
    distance = np.full(free.shape, np.inf, np.float32)
    if not free[seed]:
        return distance
    allowed = free.astype(np.uint8)
    reached = np.zeros(free.shape, np.uint8)
    reached[seed] = 1
    distance[seed] = 0.0
    level = 0
    while True:
        grown = cv2.dilate(reached, CROSS if level % 2 == 0 else SQUARE) & allowed
        new = (grown > reached)
        if not new.any():
            return distance
        level += 1
        distance[new] = level * resolution
        reached = grown


def _ray_cells(grid: FloorGrid, x: float, z: float, headings: np.ndarray,
               max_range: float) -> tuple[np.ndarray, tuple[np.ndarray, np.ndarray, np.ndarray]]:
    samples = np.arange(0.0, max_range + 1e-9, grid.resolution / 2)
    xs = x + np.cos(headings)[:, None] * samples[None, :]
    zs = z + np.sin(headings)[:, None] * samples[None, :]
    return samples, grid.cells(xs, zs)


def _first_stop(stops: np.ndarray, cells: tuple[np.ndarray, np.ndarray, np.ndarray]) -> np.ndarray:
    i, j, inside = cells
    blocked = stops[i, j] | ~inside
    return np.where(blocked.any(axis=1), blocked.argmax(axis=1), i.shape[1])


def cast(grid: FloorGrid, stops: np.ndarray, x: float, z: float, headings: np.ndarray,
         max_range: float) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """March rays until an obstacle or map edge, returning distances and the clear samples."""
    samples, cells = _ray_cells(grid, x, z, headings, max_range)
    first = _first_stop(stops, cells)
    before = np.arange(samples.size)[None, :] < first[:, None]
    travelled = np.where(first < samples.size, samples[np.minimum(first, samples.size - 1)], max_range)
    return travelled, samples, before


def visible(scene: Scene, grid: FloorGrid, occluders: np.ndarray, pose: SimPose,
            max_range: float, *, clear_prefix: np.ndarray | None = None) -> tuple[np.ndarray, np.ndarray]:
    """Floor and obstacle cells in view, optionally recording empty space along their sightlines."""
    half = scene.horizontal_fov / 2
    bearings = np.linspace(-half, half, max(2, math.ceil(math.degrees(scene.horizontal_fov) * 2)))
    samples, cells = _ray_cells(grid, pose.x, pose.z, pose.heading - bearings, max_range)
    i, j, inside = cells
    first = _first_stop(occluders, cells)
    before = np.arange(samples.size)[None, :] < first[:, None]
    near = scene.camera_height / math.tan(scene.camera_pitch + scene.vertical_fov / 2)
    seen = before & inside & (samples[None, :] >= near)
    floor = np.zeros(grid.shape, bool)
    floor[i[seen], j[seen]] = True
    hit_index = np.minimum(first, samples.size - 1)
    rows = np.arange(bearings.size)
    hit_i, hit_j = i[rows, hit_index], j[rows, hit_index]
    hits = occluders[hit_i, hit_j] & inside[rows, hit_index]
    walls = np.zeros(grid.shape, bool)
    walls[hit_i[hits], hit_j[hits]] = True
    if clear_prefix is not None:
        # A sightline to a visible surface also certifies the space between
        # the camera and that surface, even where it does not image the floor.
        prefix = before & (seen.any(axis=1) | hits)[:, None] & (samples[None, :] < near)
        clear_prefix[i[prefix], j[prefix]] = True
    return floor, walls


def clusters(mask: np.ndarray, *, min_cells: int) -> list[np.ndarray]:
    """8-connected groups of ``mask`` cells, each an (n, 2) array of cell indices."""
    count, labels = cv2.connectedComponents(mask.astype(np.uint8), connectivity=8)
    groups = []
    for label in range(1, count):
        cells = np.argwhere(labels == label)
        if len(cells) >= min_cells:
            groups.append(cells)
    return groups


def segment_clear(free: np.ndarray, grid: FloorGrid, a: tuple[float, float], b: tuple[float, float]) -> bool:
    """Whether every grid sample on the segment from ``a`` to ``b`` is a ``free`` cell."""
    length = math.hypot(b[0] - a[0], b[1] - a[1])
    steps = max(2, math.ceil(length / (grid.resolution / 2)))
    t = np.linspace(0.0, 1.0, steps)
    i, j, inside = grid.cells(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
    return bool(np.all(inside & free[i, j]))
