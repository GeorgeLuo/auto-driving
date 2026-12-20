"""Floor geometry shared by mapping and callers that supply their own occupancy."""

from __future__ import annotations

import math
from dataclasses import dataclass
from functools import lru_cache

import cv2
import numpy as np

RESOLUTION = 0.05
UNKNOWN, FREE, OCCUPIED, PRIOR = -1, 0, 1, 2
CROSS = cv2.getStructuringElement(cv2.MORPH_CROSS, (3, 3))
SQUARE = np.ones((3, 3), np.uint8)


@lru_cache(maxsize=8)
def _cached_centres(columns: float, rows: float, resolution: float) -> tuple[np.ndarray, np.ndarray]:
    nx = math.ceil(columns / resolution)
    nz = math.ceil(rows / resolution)
    xs = -columns / 2 + (np.arange(nx) + 0.5) * resolution
    zs = -rows / 2 + (np.arange(nz) + 0.5) * resolution
    gx, gz = np.meshgrid(xs, zs, indexing="ij")
    gx.setflags(write=False)
    gz.setflags(write=False)
    return gx, gz


@dataclass(frozen=True)
class FloorGrid:
    """A fixed local window for indexing observations in a common map frame."""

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
        return _cached_centres(self.columns, self.rows, self.resolution)

    def cells(self, xs: np.ndarray, zs: np.ndarray) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """Cell indices of many points, and which points fall inside the map."""
        nx, nz = self.shape
        i = np.floor((xs + self.columns / 2) / self.resolution).astype(np.int64)
        j = np.floor((zs + self.rows / 2) / self.resolution).astype(np.int64)
        inside = (i >= 0) & (i < nx) & (j >= 0) & (j < nz)
        return np.clip(i, 0, nx - 1), np.clip(j, 0, nz - 1), inside


@dataclass(frozen=True, eq=False)
class BeliefRaster:
    """Expose floor and both boundary classes with their place-0 grid geometry."""

    grid: FloorGrid
    observed: np.ndarray


def disk(radius_cells: float) -> np.ndarray:
    size = 2 * math.ceil(radius_cells) + 1
    centre = size // 2
    ys, xs = np.mgrid[:size, :size]
    return ((xs - centre) ** 2 + (ys - centre) ** 2 <= radius_cells ** 2).astype(np.uint8)


def _dilate_sparse(mask: np.ndarray, kernel: np.ndarray, pad: int) -> np.ndarray:
    ys, xs = np.nonzero(mask)
    y0, y1 = max(0, int(ys.min()) - pad), min(mask.shape[0], int(ys.max()) + pad + 1)
    x0, x1 = max(0, int(xs.min()) - pad), min(mask.shape[1], int(xs.max()) + pad + 1)
    out = np.zeros(mask.shape, bool)
    out[y0:y1, x0:x1] = cv2.dilate(mask[y0:y1, x0:x1].astype(np.uint8), kernel).astype(bool)
    return out


def _dilate_via_complement(mask: np.ndarray, kernel: np.ndarray, pad: int) -> np.ndarray:
    comp = ~mask
    ys, xs = np.nonzero(comp)
    ky0, ky1 = int(ys.min()), int(ys.max()) + 1
    kx0, kx1 = int(xs.min()), int(xs.max()) + 1
    y0, y1 = max(0, ky0 - pad), min(mask.shape[0], ky1 + pad)
    x0, x1 = max(0, kx0 - pad), min(mask.shape[1], kx1 + pad)
    eroded = cv2.erode(comp[y0:y1, x0:x1].astype(np.uint8), kernel, borderType=cv2.BORDER_CONSTANT, borderValue=1).astype(bool)
    out = np.ones(mask.shape, bool)
    out[ky0:ky1, kx0:kx1] = ~eroded[ky0 - y0:ky1 - y0, kx0 - x0:kx1 - x0]
    return out


def within_radius(mask: np.ndarray, radius: float, resolution: float = RESOLUTION) -> np.ndarray:
    """Cells within ``radius`` metres of any cell of ``mask``."""
    nnz = int(np.count_nonzero(mask))
    if nnz == 0:
        return np.zeros(mask.shape, bool)
    if nnz == mask.size:
        return np.ones(mask.shape, bool)
    kernel = disk(radius / resolution)
    pad = kernel.shape[0] // 2
    return _dilate_sparse(mask, kernel, pad) if nnz <= mask.size // 2 else _dilate_via_complement(mask, kernel, pad)


def wavefront(free: np.ndarray, seed: tuple[int, int], resolution: float = RESOLUTION) -> np.ndarray:
    """Path length in metres from ``seed`` through ``free`` cells, inf where unreachable.

    Alternating cross and square growth approximates Euclidean path length (an
    octagonal metric, within about 8%).
    """
    distance = np.full(free.shape, np.inf, np.float32)
    if not free[seed]:
        return distance
    ys, xs = np.nonzero(free)
    y0, y1 = max(0, int(ys.min()) - 1), min(free.shape[0], int(ys.max()) + 2)
    x0, x1 = max(0, int(xs.min()) - 1), min(free.shape[1], int(xs.max()) + 2)
    allowed = free[y0:y1, x0:x1].astype(np.uint8)
    sub_dist = np.full(allowed.shape, np.inf, np.float32)
    reached = np.zeros(allowed.shape, np.uint8)
    sy, sx = seed[0] - y0, seed[1] - x0
    reached[sy, sx] = 1
    sub_dist[sy, sx] = 0.0
    level = 0
    while True:
        grown = cv2.dilate(reached, CROSS if level % 2 == 0 else SQUARE) & allowed
        new = grown > reached
        if not new.any():
            distance[y0:y1, x0:x1] = sub_dist
            return distance
        level += 1
        sub_dist[new] = level * resolution
        reached = grown


def ray_cells(grid: FloorGrid, x: float, z: float, headings: np.ndarray,
               max_range: float) -> tuple[np.ndarray, tuple[np.ndarray, np.ndarray, np.ndarray]]:
    """Sample each heading at half-cell intervals, retaining off-grid samples."""
    samples = np.arange(0.0, max_range + 1e-9, grid.resolution / 2)
    xs = x + np.cos(headings)[:, None] * samples[None, :]
    zs = z + np.sin(headings)[:, None] * samples[None, :]
    return samples, grid.cells(xs, zs)


def first_stop(stops: np.ndarray, cells: tuple[np.ndarray, np.ndarray, np.ndarray]) -> np.ndarray:
    """Index of the first obstacle or grid exit, or sample count for a clear ray."""
    i, j, inside = cells
    blocked = stops[i, j] | ~inside
    return np.where(blocked.any(axis=1), blocked.argmax(axis=1), i.shape[1])


@dataclass(frozen=True)
class GridView:
    """The rectified field and floor range used to check what a viewpoint could see."""

    horizontal_fov: float
    near: float
    far: float
    rays_per_degree: float = 2.0
    range_step_cells: float = 0.5
    facing_step: float | None = None

    def bearings(self) -> np.ndarray:
        half = self.horizontal_fov / 2
        return np.linspace(-half, half, max(2, math.ceil(math.degrees(self.horizontal_fov) * self.rays_per_degree)))


def visible_cells(
    grid: FloorGrid, occluders: np.ndarray, view: GridView, *, x: float, z: float, heading: float,
) -> tuple[np.ndarray, np.ndarray]:
    """Floor and obstacle cells in view. Wall hits do not certify floor below the frustum."""
    samples, cells = ray_cells(grid, x, z, heading - view.bearings(), view.far)
    i, j, inside = cells
    first = first_stop(occluders, cells)
    before = np.arange(samples.size)[None, :] < first[:, None]
    seen = before & inside & (samples[None, :] >= view.near)
    floor = np.zeros(grid.shape, bool)
    floor[i[seen], j[seen]] = True
    hit_index = np.minimum(first, samples.size - 1)
    rows = np.arange(first.size)
    hit_i, hit_j = i[rows, hit_index], j[rows, hit_index]
    hits = occluders[hit_i, hit_j] & inside[rows, hit_index]
    walls = np.zeros(grid.shape, bool)
    walls[hit_i[hits], hit_j[hits]] = True
    return floor, walls


def _local_unique_flat(i: np.ndarray, j: np.ndarray, ncols: int) -> np.ndarray:
    if not i.size:
        return np.empty(0, dtype=np.intp)
    i0, i1 = int(i.min()), int(i.max()) + 1
    j0, j1 = int(j.min()), int(j.max()) + 1
    local = np.zeros((i1 - i0, j1 - j0), bool)
    local[i - i0, j - j0] = True
    li, lj = np.nonzero(local)
    return (li + i0) * ncols + (lj + j0)


def _stop_hits(
    occluders: np.ndarray, i: np.ndarray, j: np.ndarray, *, inside: np.ndarray, first: np.ndarray, sample_count: int,
) -> np.ndarray:
    stopped = first < sample_count
    if not stopped.any():
        return np.empty(0, dtype=np.intp)
    sr, sf = np.flatnonzero(stopped), first[stopped]
    hi, hj = i[sr, sf], j[sr, sf]
    hit_mask = inside[sr, sf] & occluders[hi, hj]
    return _local_unique_flat(hi[hit_mask], hj[hit_mask], occluders.shape[1])


@dataclass(frozen=True, eq=False)
class _DiagonalSteps:
    """The side cells a ray enters between two samples that differ in both indices.

    A step shorter than one cell changes each index by at most one, so the segment between two such samples
    enters exactly one of the two side cells, or both at their shared corner. Arrays are per step ``k`` (from
    sample ``k`` to ``k + 1``): whether it is diagonal, the side cell entered first, the other side cell and
    whether the segment passes the exact corner (entering both).
    """

    diagonal: np.ndarray
    first: tuple[np.ndarray, np.ndarray]
    other: tuple[np.ndarray, np.ndarray]
    corner: np.ndarray
    enters: np.ndarray  # the step enters an occluder at its first side cell
    enters_other: np.ndarray  # the step passes the corner into an occluder at the other side cell

    @classmethod
    def of(cls, grid: FloorGrid, occluders: np.ndarray, cells: tuple[np.ndarray, np.ndarray, np.ndarray], *,
           x: float, z: float, headings: np.ndarray) -> _DiagonalSteps:
        i, j, inside = cells
        diagonal = (np.diff(i, axis=1) != 0) & (np.diff(j, axis=1) != 0) & inside[:, 1:] & inside[:, :-1]
        with np.errstate(divide="ignore", invalid="ignore"):
            sx = (-grid.columns / 2 + np.maximum(i[:, :-1], i[:, 1:]) * grid.resolution - x) / np.cos(headings)[:, None]
            sz = (-grid.rows / 2 + np.maximum(j[:, :-1], j[:, 1:]) * grid.resolution - z) / np.sin(headings)[:, None]
        # Crossing the x boundary first enters (i[k + 1], j[k]); crossing z first enters (i[k], j[k + 1]).
        x_first = sx <= sz
        first = np.where(x_first, i[:, 1:], i[:, :-1]), np.where(x_first, j[:, :-1], j[:, 1:])
        other = np.where(x_first, i[:, :-1], i[:, 1:]), np.where(x_first, j[:, 1:], j[:, :-1])
        corner = x_first & (sz <= sx)
        return cls(diagonal, first, other, corner, diagonal & occluders[first],
                   diagonal & corner & occluders[other])

    def blocked(self) -> np.ndarray:
        """Per sample: whether the step into it entered an occluder (never the first sample)."""
        out = np.zeros((self.diagonal.shape[0], self.diagonal.shape[1] + 1), bool)
        out[:, 1:] = self.enters | self.enters_other
        return out

    def after(self, first: np.ndarray, hits: np.ndarray, ncols: int) -> tuple[np.ndarray, np.ndarray]:
        """The hit occluders including side cells a ray stopped in, and the side cells it passed before stopping."""
        rows = np.flatnonzero((first >= 1) & (first <= self.diagonal.shape[1]))
        rows = rows[(self.enters | self.enters_other)[rows, first[rows] - 1]]
        step = first[rows] - 1
        entered = self.enters[rows, step]
        cornered = self.enters_other[rows, step]
        face_i = np.concatenate((self.first[0][rows, step][entered], self.other[0][rows, step][cornered]))
        face_j = np.concatenate((self.first[1][rows, step][entered], self.other[1][rows, step][cornered]))
        if face_i.size:
            hits = np.union1d(hits, _local_unique_flat(face_i, face_j, ncols))
        passed = self.diagonal & (np.arange(1, self.diagonal.shape[1] + 1)[None, :] < first[:, None])
        crossed = _local_unique_flat(np.concatenate((self.first[0][passed], self.other[0][passed & self.corner])),
                                     np.concatenate((self.first[1][passed], self.other[1][passed & self.corner])),
                                     ncols)
        return hits, crossed


def visible_floor_trace(
    grid: FloorGrid, occluders: np.ndarray, view: GridView, *, x: float, z: float, heading: float,
    crossing: bool = False, per_ray: bool = False,
) -> tuple[np.ndarray, ...]:
    """Return unique flat indices of visible floor cells, near-blind cells, and hit occluders.

    With ``crossing`` a ray also stops where the segment between two samples enters an occluder the samples
    skip diagonally. The floor kept is still the samples before that stop. A fourth array then lists the
    skipped cells the ray passed through before stopping, so a cache can see an occluder added there.
    With ``per_ray`` (and ``crossing``) two more arrays follow: each ray's seen sample cells in range order
    (flat index, -1 once the ray has stopped or left the grid) and, as a one-element array, the first sample
    index at or beyond the near limit. The first array is exactly the far part of the second's seen cells.
    """
    samples = np.arange(0.0, view.far + 1e-9, grid.resolution * view.range_step_cells)
    headings = heading - view.bearings()
    i, j, inside = grid.cells(x + np.cos(headings)[:, None] * samples[None, :],
                              z + np.sin(headings)[:, None] * samples[None, :])
    steps = (_DiagonalSteps.of(grid, occluders, (i, j, inside), x=x, z=z, headings=headings)
             if crossing and samples.size > 1 else None)
    blocked = occluders[i, j] | ~inside
    if steps is not None:
        blocked |= steps.blocked()
    first = np.where(blocked.any(axis=1), blocked.argmax(axis=1), samples.size)
    seen = (np.arange(samples.size)[None, :] < first[:, None]) & inside
    ncols = grid.shape[1]
    far = samples[None, :] >= view.near
    rays = _local_unique_flat(i[seen & far], j[seen & far], ncols)
    blind_cells = _local_unique_flat(i[seen & ~far], j[seen & ~far], ncols)
    hits = _stop_hits(occluders, i, j, inside=inside, first=first, sample_count=samples.size)
    if not crossing:
        return rays, blind_cells, hits
    traced = (rays, blind_cells, *(steps.after(first, hits, ncols) if steps is not None
                                   else (hits, np.empty(0, dtype=np.intp))))
    return (*traced, *_ray_cells(i, j, seen, far[0], ncols)) if per_ray else traced


def _ray_cells(i: np.ndarray, j: np.ndarray, seen: np.ndarray, far: np.ndarray, ncols: int
               ) -> tuple[np.ndarray, np.ndarray]:
    """Each ray's seen sample cells in range order (flat, -1 where unseen) and the first far sample index."""
    return (np.where(seen, i * ncols + j, -1).astype(np.intp),
            np.array([int(np.argmax(far)) if far.any() else far.size], dtype=np.intp))


def visible_floor_indices(
    grid: FloorGrid, occluders: np.ndarray, view: GridView, *, x: float, z: float, heading: float,
) -> np.ndarray:
    """Flat grid indices of floor cells in view, without allocating an occluder mask."""
    return visible_floor_trace(grid, occluders, view, x=x, z=z, heading=heading)[0]


def clusters(mask: np.ndarray, *, min_cells: int) -> list[np.ndarray]:
    """8-connected groups of ``mask`` cells, each an (n, 2) array of cell indices."""
    ys, xs = np.nonzero(mask)
    if ys.size < min_cells:
        return []
    y0, y1 = int(ys.min()), int(ys.max()) + 1
    x0, x1 = int(xs.min()), int(xs.max()) + 1
    count, labels = cv2.connectedComponents(mask[y0:y1, x0:x1].astype(np.uint8), connectivity=8)
    if count <= 1:
        return []
    ly, lx = np.nonzero(labels)
    lvals = labels[ly, lx]
    order = np.argsort(lvals, kind="mergesort")
    lvals = lvals[order]
    coords = np.column_stack((ly[order] + y0, lx[order] + x0))
    splits = np.flatnonzero(np.diff(lvals)) + 1
    return [chunk for chunk in np.split(coords, splits) if len(chunk) >= min_cells]


def segment_clear(free: np.ndarray, grid: FloorGrid, a: tuple[float, float], b: tuple[float, float]) -> bool:
    """Whether every grid sample on the segment from ``a`` to ``b`` is a ``free`` cell."""
    nx, nz = grid.shape
    i0 = math.floor((a[0] + grid.columns / 2) / grid.resolution)
    j0 = math.floor((a[1] + grid.rows / 2) / grid.resolution)
    i1 = math.floor((b[0] + grid.columns / 2) / grid.resolution)
    j1 = math.floor((b[1] + grid.rows / 2) / grid.resolution)
    if not (0 <= i0 < nx and 0 <= j0 < nz and 0 <= i1 < nx and 0 <= j1 < nz):
        return False
    if not (free[i0, j0] and free[i1, j1]):
        return False
    length = math.hypot(b[0] - a[0], b[1] - a[1])
    steps = max(2, math.ceil(length / (grid.resolution / 2)))
    if steps <= 2:
        return True
    t = np.linspace(0.0, 1.0, steps)[1:-1]
    i, j, inside = grid.cells(a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t)
    return bool(np.all(inside & free[i, j]))
