"""Store compact polar observations and rebuild floor masks at current Place poses."""

from __future__ import annotations

import math
from collections.abc import Callable
from dataclasses import dataclass, field

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid
from implementations.decision_cycle.perception.shared.spatial_understanding.values import BoundaryPrior, Optics

from .motion import Pose, rotation
from .parallax import FLAT, PRIOR, VERIFIED
from .registration import Contour

SCALE = 8000
MISSING, FLOOR = -2, 2
RAY = np.dtype([("bearing", "<i2"), ("range", "<u2"), ("extent", "<u2"), ("near", "<u2"),
                ("sigma", "<u2"), ("kind", "i1")])
MAX_JUMP = 0.10
MAX_COLUMNS, MAX_PATH_POINTS = 129, 128


@dataclass(frozen=True, eq=False)
class Columns:
    """Keep all columns, including missing measurements that break the scan contour."""

    bearings: np.ndarray
    ranges: np.ndarray
    near: np.ndarray
    sigma: np.ndarray
    stops: np.ndarray
    visible: np.ndarray
    epoch: int
    height: float


def floor_columns(boundary: BoundaryPrior | None, optics: Optics, *, far: float,
                  image_size: tuple[float, float] | None) -> Columns | None:
    """Intersect the column rays and bottom frustum with the floor."""
    height = optics.height
    if boundary is None or not boundary.columns or height is None or height <= 0 or optics.focal <= 0:
        return None
    columns = tuple(sorted(boundary.columns, key=lambda column: column.bearing))
    if len(columns) > MAX_COLUMNS:
        keep = np.linspace(0, len(columns) - 1, MAX_COLUMNS, dtype=int)
        columns = tuple(columns[i] for i in keep)
    bearing = np.array([column.bearing for column in columns])
    elevation = np.array([column.elevation for column in columns])
    visible = np.array([not column.abstain for column in columns]) & (elevation > 0)
    safe_angle = np.maximum(elevation, math.atan2(height, far))
    tangent = np.tan(safe_angle)
    ranges = (height / tangent).clip(0.0, far)
    sigma = np.hypot(np.array([column.elevation_sigma for column in columns]) * height / np.sin(safe_angle) ** 2,
                     (optics.height_sigma or 0.0) / tangent)
    near = _frustum_near(bearing, optics, height, far=far, image_size=image_size)
    stops = np.array([column.stop > 0 for column in columns]) & visible & (elevation >= math.atan2(height, far))
    return Columns(bearing, ranges, near, sigma, stops, visible, boundary.optics_epoch, height)


def _frustum_near(
    bearing: np.ndarray, optics: Optics, height: float, *, far: float, image_size: tuple[float, float] | None,
) -> np.ndarray:
    if image_size is None:
        # Before the first pair of frames, the rectified bearing span supplies
        # the horizontal field and the installed camera's nominal 4:3 aspect.
        bottom = math.tan(max(abs(bearing[0]), abs(bearing[-1]))) * 0.75
    else:
        bottom = image_size[1] / (2 * optics.focal)
    cp, sp = math.cos(optics.pitch), math.sin(optics.pitch)
    cr, sr = math.cos(optics.roll), math.sin(optics.roll)
    denominator = np.cos(bearing) * (bottom * cp + sp * cr) - np.sin(bearing) * sr
    return (height * max(cp * cr - bottom * sp, 0.0) / np.maximum(denominator, 1e-6)).clip(0.0, far)


@dataclass(frozen=True)
class Scan:
    """Retain the measurement epoch, polar quantization and acquisition pose within a Place."""

    pose: Pose
    tick: int
    rays: bytes = b""
    epoch: int = 0
    height: float = 0.0
    footprint: bytes = b""  # int16 forward/left samples, relative to this scan
    contacts: bytes = b""  # int16 body bearings

    @property
    def cost(self) -> int:
        return 384 + len(self.rays) + len(self.footprint) + len(self.contacts)


@dataclass(frozen=True)
class Keyframe:
    """Keep the graph pose separate so a correction can move all of its raw rays."""

    place_id: str
    pose: Pose
    covariance: tuple[float, ...]
    scans: tuple[Scan, ...] = field(default=())


def encode_columns(columns: Columns, labels: np.ndarray, extent: np.ndarray) -> bytes:
    rays = np.empty(len(columns.bearings), dtype=RAY)
    rays["bearing"] = np.rint(columns.bearings * SCALE)
    rays["range"] = np.rint(columns.ranges * SCALE)
    rays["extent"] = np.rint(extent * SCALE)
    rays["near"] = np.rint(columns.near * SCALE)
    rays["sigma"] = np.rint(np.minimum(columns.sigma, 8) * SCALE)
    rays["kind"] = np.where(columns.visible, np.where(columns.stops, labels, FLOOR), MISSING)
    return rays.tobytes()


def encode_path(path: tuple[Pose, ...], pose: Pose) -> bytes:
    if len(path) > MAX_PATH_POINTS:
        path = tuple(path[i] for i in np.linspace(0, len(path) - 1, MAX_PATH_POINTS, dtype=int))
    xy = (np.array([(point.x - pose.x, point.z - pose.z) for point in path]).reshape(-1, 2)
          @ rotation(pose.heading))
    return np.rint(xy * SCALE).clip(-32768, 32767).astype("<i2").tobytes()


def _rays(scan: Scan, height: float | None) -> tuple[np.ndarray, ...]:
    raw = np.frombuffer(scan.rays, dtype=RAY)
    ratio = height / scan.height if height and scan.height else 1.0
    bearing = raw["bearing"] / SCALE
    return (bearing, raw["range"] * (ratio / SCALE), raw["extent"] * (ratio / SCALE),
            raw["near"] * (ratio / SCALE), raw["sigma"] * (ratio / SCALE), raw["kind"])


def _polar(bearings: np.ndarray, distance: np.ndarray) -> np.ndarray:
    return np.column_stack((np.cos(bearings) * distance, np.sin(bearings) * distance))


def contour(scan: Scan, height: float | None) -> Contour:
    bearings, ranges, _, _, sigma, kind = _rays(scan, height)
    stops = np.flatnonzero((kind == PRIOR) | (kind == VERIFIED))
    joins = (np.diff(stops) == 1) & (np.abs(np.diff(ranges[stops])) <= MAX_JUMP)
    return Contour(scan.pose.points(_polar(bearings[stops], ranges[stops])), sigma[stops], joins)


@dataclass(frozen=True, eq=False)
class Observations:
    """Carry distinct floor, contact/3D and uncertain boundary masks into the mapper."""

    free: np.ndarray
    verified: np.ndarray
    prior_sigma: np.ndarray
    footprint: np.ndarray


def project(grid: FloorGrid, places: tuple[Keyframe, ...], *, height: float | None, radius: float) -> Observations:
    """Rasterize the current geometry, never joining free rays across missing columns."""
    shape = grid.shape
    free, verified, flat, footprint = (np.zeros(shape, np.uint8) for _ in range(4))
    prior = np.full(shape, np.inf, np.float32)
    # Pixels use (z, x) because the first grid dimension is x.
    offset = np.array((grid.columns, grid.rows)) / (2 * grid.resolution) - 0.5
    for place in places:
        for scan in place.scans:
            pose = place.pose.compose(scan.pose)
            _project_scan(grid, scan, pose, offset, height, free=free, verified=verified, flat=flat, prior=prior)
            local = np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE
            if len(local):
                _certify(grid, pose.points(local), radius, footprint)
            contact = np.frombuffer(scan.contacts, dtype="<i2") / SCALE
            if len(contact):
                xy = pose.points(_polar(contact, np.full(len(contact), radius)))
                i, j, inside = grid.cells(*xy.T)
                verified[i[inside], j[inside]] = 1
    clear = (flat > 0) | (verified > 0) | (footprint > 0)
    prior[clear | ~np.isfinite(prior)] = np.nan
    return Observations(free.astype(bool), verified.astype(bool), prior, footprint.astype(bool))


def _project_scan(
    grid: FloorGrid, scan: Scan, pose: Pose, offset: np.ndarray, height: float | None, *,
    free: np.ndarray, verified: np.ndarray, flat: np.ndarray, prior: np.ndarray,
) -> None:
    if not scan.rays:
        return
    bearings, ranges, extent, near, sigma, kind = _rays(scan, height)
    def pixels(points: np.ndarray) -> np.ndarray:
        return np.rint(pose.points(points) / grid.resolution + offset).astype(np.int32)[:, ::-1].copy()

    _draw_floor(bearings, extent, near, kind, pixels, free=free, resolution=grid.resolution)
    _draw_endpoints(grid, pose, bearings, ranges, kind, sigma=sigma, pixels=pixels,
                    verified=verified, flat=flat, prior=prior)


def _draw_floor(
    bearings: np.ndarray, extent: np.ndarray, near: np.ndarray, kind: np.ndarray, pixels: Callable[[np.ndarray], np.ndarray],
    *, free: np.ndarray, resolution: float,
) -> None:
    # Leave a full cell diagonal of separation from the near blind band and
    # disputed stop. Integer polygon rounding then cannot certify that band.
    half_diagonal = resolution * math.sqrt(0.5)
    near = near + half_diagonal
    limit = extent - half_diagonal * ((kind == PRIOR) | (kind == VERIFIED))
    valid = (kind != MISSING) & (limit > near)

    polygons = _floor_polygons(bearings, limit, near, valid, pixels)
    if polygons:
        cv2.fillPoly(free, polygons, 1)


def _floor_polygons(
    bearings: np.ndarray, limit: np.ndarray, near: np.ndarray, valid: np.ndarray, pixels: Callable[[np.ndarray], np.ndarray],
) -> list[np.ndarray]:
    edges = np.r_[0, np.flatnonzero(valid[1:] != valid[:-1]) + 1, len(valid)]
    polys = []
    for start, end in zip(edges[:-1], edges[1:], strict=True):
        if not valid[start]:
            continue
        headings = bearings[start:end]
        outer = limit[start:end]
        if len(outer) > 1:
            # At a discontinuity, keep each inter-column sector on the near side.
            shared = np.minimum(outer[:-1], outer[1:])
            mid = (headings[:-1] + headings[1:]) / 2
            angles = np.insert(headings, np.arange(1, len(headings)), mid)
            extent_steps = np.insert(outer, np.arange(1, len(outer)), shared)
        else:
            angles, extent_steps = headings, outer
        polygon = np.concatenate((_polar(angles, extent_steps), _polar(headings, near[start:end])[::-1]))
        polys.append(pixels(polygon))
    return polys


def _draw_endpoints(
    grid: FloorGrid, pose: Pose, bearings: np.ndarray, ranges: np.ndarray, kind: np.ndarray, *,
    sigma: np.ndarray, pixels: Callable[[np.ndarray], np.ndarray], verified: np.ndarray, flat: np.ndarray, prior: np.ndarray,
) -> None:
    xy = pose.points(_polar(bearings, ranges))
    i, j, inside = grid.cells(*xy.T)
    for label, mask in ((VERIFIED, verified), (FLAT, flat)):
        support = inside & (kind == label)
        mask[i[support], j[support]] = 1
    support = inside & (kind == PRIOR)
    np.minimum.at(prior, (i[support], j[support]), sigma[support])
    _join_endpoints(grid, bearings, ranges, kind, sigma, xy=xy, pixels=pixels, verified=verified, prior=prior)


def _join_endpoints(
    grid: FloorGrid, bearings: np.ndarray, ranges: np.ndarray, kind: np.ndarray, sigma: np.ndarray, *,
    xy: np.ndarray, pixels: Callable[[np.ndarray], np.ndarray], verified: np.ndarray, prior: np.ndarray,
) -> None:
    joined = (np.abs(np.diff(ranges)) <= MAX_JUMP) & (kind[:-1] == kind[1:]) & (np.diff(bearings) <= 0.12)
    ij = pixels(_polar(bearings, ranges))
    for index in np.flatnonzero(joined & (kind[:-1] == VERIFIED)):
        cv2.line(verified, ij[index], ij[index + 1], 1)
    # Fill small gaps between adjacent prior endpoints without bridging jambs.
    indices = np.flatnonzero(joined & (kind[:-1] == PRIOR))
    if len(indices):
        middle = (xy[indices] + xy[indices + 1]) / 2
        a, b, inside = grid.cells(*middle.T)
        np.minimum.at(prior, (a[inside], b[inside]), np.maximum(sigma[indices], sigma[indices + 1])[inside])


def _certify(grid: FloorGrid, positions: np.ndarray, radius: float, footprint: np.ndarray) -> None:
    """Certify complete cells inside a contact-free footprint with vectorized local stencils."""
    half = grid.resolution / 2
    window = math.ceil(radius / grid.resolution)
    offsets = np.arange(-window, window + 1)
    axes = np.meshgrid(offsets, offsets, indexing="ij")
    centres = (positions + np.array((grid.columns, grid.rows)) / 2) / grid.resolution
    i, j = np.floor(centres).astype(int).T
    a, b = i[:, None, None] + axes[0], j[:, None, None] + axes[1]
    dx = np.abs(a + 0.5 - centres[:, 0, None, None]) * grid.resolution + half
    dz = np.abs(b + 0.5 - centres[:, 1, None, None]) * grid.resolution + half
    nx, nz = grid.shape
    inside = (np.hypot(dx, dz) <= radius) & (a >= 0) & (a < nx) & (b >= 0) & (b < nz)
    footprint[a[inside], b[inside]] = 1
