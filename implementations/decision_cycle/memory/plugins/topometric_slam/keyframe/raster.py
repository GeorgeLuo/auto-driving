"""Regenerate the floor belief from quantized rays at the current Place poses."""

from __future__ import annotations

import math
from dataclasses import dataclass, field

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid
from implementations.decision_cycle.perception.shared.spatial_understanding.values import BoundaryPrior, Optics

from .motion import Pose, TrackBearings, relevel, rotation
from .parallax import A, B, FLAT, W_min, Samples
from .registration import Contour

SCALE = 8000
EVIDENCE_SCALE = 1024
MISSING, FLOOR, CAPPED = -2, 2, 3
RAY = np.dtype([("bearing", "<i2"), ("elevation", "<i2"), ("sigma", "<u2"), ("prior", "<i2"),
                ("odds", "<i2"), ("weight", "<u2"), ("kind", "i1")])
FLOOR_RAY = np.dtype([("bearing", "<i2"), ("elevation", "<i2"), ("odds", "<i2"), ("weight", "<u2"),
                      ("prior", "<u2")])
MAX_JUMP = 0.10
MAX_COLUMNS, MAX_PATH_POINTS, MAX_FLOOR_RAYS = 129, 128, 129


@dataclass(frozen=True, eq=False)
class Columns:
    """Keep original angles and support alongside the current floor intersection."""

    bearings: np.ndarray
    elevation: np.ndarray
    angular_sigma: np.ndarray
    prior: np.ndarray
    visible: np.ndarray
    near: np.ndarray
    ranges: np.ndarray
    sigma: np.ndarray
    stops: np.ndarray
    over_cap: np.ndarray
    epoch: int
    height: float


def _intersect(elevation: np.ndarray, angular_sigma: np.ndarray, prior: np.ndarray, *, height: float, far: float
               ) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    cap_angle = math.atan2(height, far)
    safe = np.maximum(elevation, cap_angle)
    ranges = height / np.tan(safe)
    over_cap = (prior > 0) & (elevation < cap_angle)
    # A censored stop has no boundary inside the view. Its near-side support
    # ends at the cap or sooner, allowing for row/elevation uncertainty.
    near_stop = np.clip(elevation + 2 * angular_sigma, cap_angle, math.pi / 2)
    ranges[over_cap] = height / np.tan(near_stop[over_cap])
    return ranges, angular_sigma * height / np.sin(safe) ** 2, over_cap


def floor_columns(boundary: BoundaryPrior | None, optics: Optics, *, far: float,
                  height: float | None, image_size: tuple[float, float] | None) -> Columns | None:
    """Intersect the departure rays only when calibration has identified κ."""
    if boundary is None or not boundary.columns or height is None or height <= 0 or optics.focal <= 0:
        return None
    columns = tuple(sorted(boundary.columns, key=lambda column: column.bearing))
    if len(columns) > MAX_COLUMNS:
        keep = np.linspace(0, len(columns) - 1, MAX_COLUMNS, dtype=int)
        columns = tuple(columns[i] for i in keep)
    bearing = np.array([column.bearing for column in columns])
    elevation = np.array([column.elevation for column in columns])
    angular_sigma = np.array([column.elevation_sigma for column in columns])
    visible = np.array([not column.abstain for column in columns]) & (elevation > 0)
    prior = np.where(visible, [column.stop for column in columns], 0)
    ranges, sigma, over_cap = _intersect(elevation, angular_sigma, prior, height=height, far=far)
    near = _frustum_near(bearing, optics, height, far=far, image_size=image_size)
    return Columns(bearing, elevation, angular_sigma, prior, visible, near, ranges, sigma,
                   (prior > 0) & ~over_cap, over_cap, boundary.optics_epoch, height)


def _frustum_near(
    bearing: np.ndarray, optics: Optics, height: float, *, far: float, image_size: tuple[float, float] | None,
) -> np.ndarray:
    if image_size is None:
        # Before the first track pair, use the installed camera's 4:3 aspect.
        bottom = math.tan(max(abs(bearing[0]), abs(bearing[-1]))) * 0.75
    else:
        bottom = image_size[1] / (2 * optics.focal)
    cp, sp = math.cos(optics.pitch), math.sin(optics.pitch)
    cr, sr = math.cos(optics.roll), math.sin(optics.roll)
    denominator = np.cos(bearing) * (bottom * cp + sp * cr) - np.sin(bearing) * sr
    return (height * max(cp * cr - bottom * sp, 0.0) / np.maximum(denominator, 1e-6)).clip(0.0, far)


@dataclass(frozen=True)
class Scan:
    """Keep angular observations and their optics epoch so poses and optics can change."""

    pose: Pose
    tick: int
    rays: bytes = b""
    epoch: int = 0
    optics: Optics | None = None
    floor_rays: bytes = b""
    floor_optics: Optics | None = None
    footprint: bytes = b""  # int16 forward/left samples, relative to this scan
    contacts: bytes = b""  # int16 body bearing and detection weight

    @property
    def cost(self) -> int:
        return 384 + len(self.rays) + len(self.floor_rays) + len(self.footprint) + len(self.contacts)


@dataclass(frozen=True)
class Keyframe:
    """Hold raw scans apart from the graph pose so all scans move with the Place."""

    place_id: str
    pose: Pose
    covariance: tuple[float, ...]
    scans: tuple[Scan, ...] = field(default=())


def encode_columns(columns: Columns, labels: np.ndarray, samples: Samples | None = None) -> bytes:
    rays = np.zeros(len(columns.bearings), dtype=RAY)
    rays["bearing"] = np.rint(columns.bearings * SCALE)
    rays["elevation"] = np.rint(columns.elevation * SCALE)
    rays["sigma"] = np.rint(np.clip(columns.angular_sigma, 0, 8) * SCALE)
    rays["prior"] = np.rint(np.clip(columns.prior, -16, 16) * EVIDENCE_SCALE)
    rays["kind"] = np.where(columns.visible, np.where(columns.stops, labels, np.where(columns.over_cap, CAPPED, FLOOR)), MISSING)
    if samples is not None:
        _encode_samples(rays, samples.odds, samples.weight)
    return rays.tobytes()


def _encode_samples(rays: np.ndarray, odds: np.ndarray, weight: np.ndarray) -> None:
    rays["odds"] = np.rint(np.clip(odds, 2 * B, 2 * A) * EVIDENCE_SCALE)
    rays["weight"] = np.rint(np.clip(weight, 0, 63) * EVIDENCE_SCALE)


def encode_floor(columns: Columns, tracks: TrackBearings, samples: Samples, *, far: float, scale: float, resolution: float) -> bytes:
    """Keep ground-speed patches within a visible column's conservative range.

    Each patch contributes at its tracked point. Geometry between sparse
    tracks stays unknown because the inputs give no dense observability mask.
    """
    bearings = np.arctan2(tracks.current[:, 1], tracks.current[:, 0])
    elevation = np.arctan(-tracks.current[:, 2])
    distance = columns.height / np.maximum(-tracks.current[:, 2], 1e-6)
    nearest = np.abs(columns.bearings[:, None] - bearings).argmin(axis=0)
    safe = np.where(columns.stops, columns.ranges - 2 * scale * columns.sigma, columns.ranges)
    valid = ((samples.weight > 0) & columns.visible[nearest] & (distance < np.minimum(far, safe[nearest]))
             & (bearings >= columns.bearings[0]) & (bearings <= columns.bearings[-1]))
    ids = np.flatnonzero(valid)
    if len(ids) > MAX_FLOOR_RAYS:
        ids = ids[np.linspace(0, len(ids) - 1, MAX_FLOOR_RAYS, dtype=int)]
    rays = np.empty(len(ids), dtype=FLOOR_RAY)
    rays["bearing"] = np.rint(bearings[ids] * SCALE)
    rays["elevation"] = np.rint(elevation[ids] * SCALE)
    _encode_samples(rays, samples.odds[ids], samples.weight[ids])
    column = nearest[ids]
    w = 1 / (1 + (scale * columns.sigma[column] / resolution) ** 2)
    rays["prior"] = np.rint(w * np.clip(-columns.prior[column], 0, A) * EVIDENCE_SCALE)
    return rays.tobytes()


def encode_path(path: tuple[Pose, ...], pose: Pose) -> bytes:
    if len(path) > MAX_PATH_POINTS:
        path = tuple(path[i] for i in np.linspace(0, len(path) - 1, MAX_PATH_POINTS, dtype=int))
    xy = (np.array([(point.x - pose.x, point.z - pose.z) for point in path]).reshape(-1, 2)
          @ rotation(pose.heading))
    return np.rint(xy * SCALE).clip(-32768, 32767).astype("<i2").tobytes()


def ray_angles(raw: np.ndarray, source: Optics | None, target: Optics) -> tuple[np.ndarray, np.ndarray]:
    """Relinearize raw rays through the acquisition optics when the epoch changes."""
    bearing, elevation = raw["bearing"] / SCALE, raw["elevation"] / SCALE
    if source is not None and source != target:
        xyz = relevel(np.column_stack((np.cos(bearing), np.sin(bearing), -np.tan(elevation))), source, target)
        return np.arctan2(xyz[:, 1], xyz[:, 0]), np.arctan(-xyz[:, 2])
    return bearing, elevation


def _polar(bearings: np.ndarray, distance: np.ndarray) -> np.ndarray:
    return np.column_stack((np.cos(bearings) * distance, np.sin(bearings) * distance))


@dataclass(frozen=True, eq=False)
class Endpoints:
    """Associate each reprojected stop with its original ray and uncertainty."""

    points: np.ndarray
    sigma: np.ndarray
    indices: np.ndarray
    joins: np.ndarray


def endpoints(scan: Scan, height: float, optics: Optics, *, far: float) -> Endpoints:
    raw = np.frombuffer(scan.rays, dtype=RAY)
    bearings, elevation = ray_angles(raw, scan.optics, optics)
    ranges, sigma, capped = _intersect(elevation, raw["sigma"] / SCALE, raw["prior"], height=height, far=far)
    stops = np.flatnonzero((raw["prior"] > 0) & ~capped & (elevation > 0) & (raw["kind"] != MISSING))
    joins = (np.diff(stops) == 1) & (np.abs(np.diff(ranges[stops])) <= MAX_JUMP)
    return Endpoints(_polar(bearings[stops], ranges[stops]), sigma[stops], stops, joins)


def contour(scan: Scan, height: float | None, optics: Optics | None, *, far: float) -> Contour:
    if height is None or optics is None:
        return Contour(np.empty((0, 2)), np.empty(0), np.empty(0, bool))
    ends = endpoints(scan, height, optics, far=far)
    # Registration uses the departure contour as a geometric proposal. A
    # departure already seen moving at ground speed provides no wall constraint.
    keep = np.frombuffer(scan.rays, dtype=RAY)["kind"][ends.indices] != FLAT
    chosen = np.flatnonzero(keep)
    joins = (np.diff(chosen) == 1) & ends.joins[chosen[:-1]]
    return Contour(scan.pose.points(ends.points[keep]), ends.sigma[keep], joins)


@dataclass(frozen=True, eq=False)
class Observations:
    """Expose fused floor, verified geometry and uncertain limits to the shared mapper."""

    free: np.ndarray
    verified: np.ndarray
    prior_sigma: np.ndarray
    footprint: np.ndarray
    zero_parallax: np.ndarray
    traversed_centres: np.ndarray


@dataclass(frozen=True, eq=False)
class Fusion:
    """Retain source totals so prior confidence alone cannot certify floor or structure."""

    prior: np.ndarray
    prior_floor: np.ndarray
    sigma: np.ndarray
    parallax: np.ndarray
    weight: np.ndarray
    traversed: np.ndarray
    centres: np.ndarray
    contact: np.ndarray

    @classmethod
    def empty(cls, shape: tuple[int, int]) -> Fusion:
        return cls(np.zeros(shape, np.float32), np.zeros(shape, np.float32), np.full(shape, np.nan, np.float32),
                   np.zeros(shape, np.float32), np.zeros(shape, np.float32),
                   np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, np.float32))

    def observations(self) -> Observations:
        """Add weighted source log odds and preserve the winning source's provenance.

        Prior observations are correlated proposals, so retain the strongest
        one per cell. Traversal and contact each contribute once per cell.
        The bounded log odds model is an approximation to source confidence.
        """
        parallax = np.clip(self.parallax, 2 * B, 2 * A)
        odds = self.prior - self.prior_floor + parallax + (8 * A) * self.contact - (3 * A) * self.traversed
        verified = (odds > A) & ((parallax > A) | (self.contact > 0))
        footprint = (odds < B) & self.traversed & ~verified
        floor = (odds < B) & (parallax < B) & (self.weight > W_min) & ~verified
        prior = (odds > 0) & (self.prior > 0) & ~verified
        return Observations(floor, verified, np.where(prior, self.sigma, np.nan), footprint,
                            prior & (self.weight == 0), self.centres & ~verified)


def project(
    grid: FloorGrid, places: tuple[Keyframe, ...], *, height: float | None, optics: Optics | None,
    far: float, radius: float, scale: float = 1.0,
) -> Observations:
    """Derive temporary cells from polar evidence at the current height and optics.

    Geometry is relinearized. The stored likelihoods and angular deviations
    still describe each acquisition, so this is cheaper than re-running the
    two-frame fit for every acquired pair after an optics update.
    """
    fusion = Fusion.empty(grid.shape)
    for place in places:
        for scan in place.scans:
            pose = place.pose.compose(scan.pose)
            if height is not None and optics is not None:
                _project_scan(grid, scan, pose, height=height, optics=optics, far=far, scale=scale, fusion=fusion)
            local = np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE
            if len(local):
                positions = pose.points(local)
                _certify(grid, positions, radius, fusion.traversed)
                i, j, inside = grid.cells(*positions.T)
                fusion.centres[i[inside], j[inside]] = True
            contact = np.frombuffer(scan.contacts, dtype="<i2").reshape(-1, 2) / SCALE
            if len(contact):
                xy = pose.points(_polar(contact[:, 0], np.full(len(contact), radius)))
                i, j, inside = grid.cells(*xy.T)
                np.maximum.at(fusion.contact, (i[inside], j[inside]), contact[inside, 1])
    return fusion.observations()


def _project_scan(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics,
    far: float, scale: float, fusion: Fusion,
) -> None:
    ends = endpoints(scan, height, optics, far=far)
    raw = np.frombuffer(scan.rays, dtype=RAY)[ends.indices]
    xy = pose.points(ends.points)
    _project_prior(grid, ends, raw, xy, scale=scale, fusion=fusion)
    floor = np.frombuffer(scan.floor_rays, dtype=FLOOR_RAY)
    bearing, elevation = ray_angles(floor, scan.floor_optics, optics)
    distance = height / np.maximum(np.tan(elevation), 1e-6)
    visible = (elevation > 0) & (distance <= far)
    floor_xy = pose.points(_polar(bearing[visible], distance[visible]))
    i, j, inside = grid.cells(*floor_xy.T)
    np.maximum.at(fusion.prior_floor, (i[inside], j[inside]), floor["prior"][visible][inside] / EVIDENCE_SCALE)
    _add_parallax(grid, np.concatenate((xy, floor_xy)),
                  np.concatenate((raw["odds"], floor["odds"][visible])) / EVIDENCE_SCALE,
                  np.concatenate((raw["weight"], floor["weight"][visible])) / EVIDENCE_SCALE, fusion)


def _project_prior(grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *, scale: float, fusion: Fusion) -> None:
    """Place calibrated boundary proposals without treating them as confirmed structure."""
    # Midpoints interpolate only adjacent departures. Interpolation carries the
    # weaker prior and no independent parallax likelihood.
    joined = np.flatnonzero(ends.joins)
    prior_xy = np.concatenate((xy, (xy[joined] + xy[joined + 1]) / 2))
    sigma = np.concatenate((ends.sigma, np.maximum(ends.sigma[joined], ends.sigma[joined + 1])))
    log_odds = np.concatenate((raw["prior"], np.minimum(raw["prior"][joined], raw["prior"][joined + 1])))
    prior_w = 1 / (1 + (sigma * scale / grid.resolution) ** 2)
    i, j, inside = grid.cells(*prior_xy.T)
    prior_odds = (prior_w * np.clip(log_odds / EVIDENCE_SCALE, 0, A)).astype(fusion.prior.dtype)
    stronger = inside & (prior_odds > fusion.prior[i, j])
    fusion.sigma[i[stronger], j[stronger]] = np.nan
    np.maximum.at(fusion.prior, (i[inside], j[inside]), prior_odds[inside])
    supports = inside & (prior_odds == fusion.prior[i, j])
    np.fmin.at(fusion.sigma, (i[supports], j[supports]), sigma[supports])

def _add_parallax(grid: FloorGrid, xy: np.ndarray, odds: np.ndarray, weight: np.ndarray, fusion: Fusion) -> None:
    """Average same-pair samples in one cell before adding independent frame pairs."""
    if not len(weight):
        return
    i, j, inside = grid.cells(*xy.T)
    use = inside & (weight > 0)
    cells = np.ravel_multi_index((i[use], j[use]), grid.shape)
    unique, index, counts = np.unique(cells, return_inverse=True, return_counts=True)
    fusion.parallax.flat[unique] += np.bincount(index, weights=odds[use]) / counts
    fusion.weight.flat[unique] += np.bincount(index, weights=weight[use]) / counts


def _certify(grid: FloorGrid, positions: np.ndarray, radius: float, footprint: np.ndarray) -> None:
    """Certify complete cells inside a contact-free footprint using local stencils."""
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
