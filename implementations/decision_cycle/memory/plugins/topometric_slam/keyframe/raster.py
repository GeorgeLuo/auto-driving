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
MIN_PRIOR_ODDS = 0.5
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
    image_size: tuple[float, float] | None = None
    floor_position_margin: float = 0.0  # two-sigma translation at acquisition
    floor_heading_margin: float = 0.0  # two-sigma heading at acquisition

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

    A nearer elevated patch bounds the ground segment in its column.
    """
    bearings = np.arctan2(tracks.current[:, 1], tracks.current[:, 0])
    elevation = np.arctan(-tracks.current[:, 2])
    distance = columns.height / np.maximum(-tracks.current[:, 2], 1e-6)
    nearest = np.abs(columns.bearings[:, None] - bearings).argmin(axis=0)
    safe = np.where(columns.stops, columns.ranges - 2 * scale * columns.sigma, columns.ranges)
    valid = ((samples.weight > 0) & columns.visible[nearest] & (distance < np.minimum(far, safe[nearest]))
             & (bearings >= columns.bearings[0]) & (bearings <= columns.bearings[-1]))
    elevated = samples.odds > 0
    if samples.elevated is not None:
        elevated |= samples.elevated
    elevated &= (elevation > 0) & (bearings >= columns.bearings[0]) & (bearings <= columns.bearings[-1])
    closest = np.full(len(columns.bearings), np.inf)
    np.minimum.at(closest, nearest[elevated], distance[elevated])
    ids = np.flatnonzero(valid & (samples.odds < 0) & (distance < closest[nearest]))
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
    prior_free: np.ndarray
    wall_moat: np.ndarray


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
    imaged_floor: np.ndarray
    wall_moat: np.ndarray

    @classmethod
    def empty(cls, shape: tuple[int, int]) -> Fusion:
        return cls(np.zeros(shape, np.float32), np.zeros(shape, np.float32), np.full(shape, np.nan, np.float32),
                   np.zeros(shape, np.float32), np.zeros(shape, np.float32),
                   np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, np.float32),
                   np.zeros(shape, bool), np.zeros(shape, bool))

    def observations(self) -> Observations:
        """Add weighted source log odds and preserve the winning source's provenance.

        Prior observations are correlated proposals, so retain the strongest
        one per cell. Traversal and contact each contribute once per cell.
        The bounded log odds model is an approximation to source confidence.
        """
        parallax = np.clip(self.parallax, 2 * B, 2 * A)
        net_prior = np.maximum(0.0, self.prior - self.prior_floor)
        odds = net_prior + parallax + (8 * A) * self.contact - (3 * A) * self.traversed
        verified = (odds > A) & ((parallax > A) | (self.contact > 0))
        footprint = (odds < B) & self.traversed & ~verified
        floor = (odds < B) & (parallax < B) & (self.weight > W_min) & ~verified
        prior = (odds >= MIN_PRIOR_ODDS) & (net_prior >= MIN_PRIOR_ODDS) & ~verified
        prior_free = self.imaged_floor & ~(verified | prior | floor | footprint)
        return Observations(floor, verified, np.where(prior, self.sigma, np.nan), footprint,
                            prior & (self.weight == 0), self.centres & ~verified, prior_free,
                            self.wall_moat & ~(verified | prior | floor | footprint | prior_free))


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
    prior_cells, prior_odds, floor_cells, tracks, moat = floor_contributions(
        grid, scan, pose, height=height, optics=optics, far=far, scale=scale,
    )
    np.maximum.at(fusion.prior_floor.ravel(), prior_cells, prior_odds)
    fusion.imaged_floor.ravel()[prior_cells] = True
    fusion.wall_moat.ravel()[moat] = True
    _project_parallax(grid, ends, raw, xy, floor_cells=floor_cells, tracks=tracks, scale=scale, fusion=fusion)


def _project_parallax(
    grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *,
    floor_cells: np.ndarray, tracks: np.ndarray, scale: float, fusion: Fusion,
) -> None:
    i, j, inside = grid.cells(*xy.T)
    # A departure patch may verify an obstacle. Only imaged floor segments
    # may certify ground, since the departure itself lies beyond the safe end.
    inside &= raw["odds"] > 0
    stop_cells = np.ravel_multi_index((i[inside], j[inside]), grid.shape)
    stop_weight = _localization_weight(ends.sigma[inside], scale, 2 * grid.resolution)
    _add_parallax(np.concatenate((stop_cells, floor_cells)),
                  np.concatenate((raw["odds"][inside] * stop_weight, tracks["odds"])) / EVIDENCE_SCALE,
                  np.concatenate((raw["weight"][inside] * stop_weight, tracks["weight"])) / EVIDENCE_SCALE, fusion)


@dataclass(frozen=True, eq=False)
class _FloorBounds:
    """The imaged radial limits and acquisition uncertainty used on each floor cell."""

    bearings: np.ndarray
    limits: np.ndarray
    position: float
    heading: float
    minima: np.ndarray | None = None

    def __post_init__(self) -> None:
        if self.minima is None and len(self.bearings) and (self.position or self.heading):
            columns = np.arange(len(self.bearings))
            minima = np.minimum.accumulate(np.where(columns >= columns[:, None], self.limits, np.inf), axis=1)
            object.__setattr__(self, "minima", minima)

    def supported(self, angle: np.ndarray, distance: np.ndarray, far_corner: np.ndarray) -> np.ndarray:
        if not len(self.bearings):
            return np.zeros(len(angle), bool)
        nominal = _bracket_limit(angle, self.bearings, self.limits)
        limit = nominal
        uncertainty = 0.0
        if self.position or self.heading:
            uncertainty = self.heading + np.arcsin(np.minimum(self.position / np.maximum(distance, 1e-12), 1))
            nearby = self._nearby_limit(angle - uncertainty, angle + uncertainty)
            # A pose perturbation that crosses a depth discontinuity must
            # respect the nearer surface.
            limit = np.where(nominal - nearby >= MAX_JUMP, nearby, nominal) - self.position
        within_range = far_corner <= limit
        if len(self.bearings) == 1:
            return within_range
        # At the edge of the image, a nominal ray can hit a square whose
        # centre was outside the camera fan.
        return within_range & (angle - uncertainty >= self.bearings[0]) & (angle + uncertainty <= self.bearings[-1])

    def _nearby_limit(self, lower: np.ndarray, upper: np.ndarray) -> np.ndarray:
        left = np.searchsorted(self.bearings, lower, side="right") - 1
        right = np.searchsorted(self.bearings, upper)
        last = len(self.bearings) - 1
        return self.minima[left.clip(0, last), right.clip(0, last)]


def floor_contributions(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, far: float, scale: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Share the production floor projections with diagnostics in flat grid indices."""
    prior_cells, prior_odds, bounds, moat = _imaged_floor(grid, scan, pose, height=height, optics=optics, far=far, scale=scale)
    floor = np.frombuffer(scan.floor_rays, dtype=FLOOR_RAY)
    bearing, elevation = ray_angles(floor, scan.floor_optics, optics)
    distance = height / np.maximum(np.tan(elevation), 1e-6)
    valid = (elevation > 0) & (distance <= far) & (floor["odds"] < 0) & (floor["weight"] > 0)
    near = _scan_near(bearing, bounds.bearings, optics, height, far=far, image_size=scan.image_size)
    floor_cells, tracks, _ = _segment_cells(grid, pose, bearing, near, np.where(valid, distance, 0), bounds=bounds)
    return prior_cells, prior_odds, floor_cells, floor[tracks], moat


def _imaged_floor(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, far: float, scale: float,
) -> tuple[np.ndarray, np.ndarray, _FloorBounds, np.ndarray]:
    """Project each visible column up to its conservative departure range."""
    raw = np.frombuffer(scan.rays, dtype=RAY)
    bearing, elevation = ray_angles(raw, scan.optics, optics)
    ranges, sigma, capped = _intersect(elevation, raw["sigma"] / SCALE, raw["prior"], height=height, far=far)
    visible = (raw["kind"] != MISSING) & (elevation > 0)
    stops = visible & (raw["prior"] > 0) & ~capped
    safe = np.where(stops, ranges - 2 * scale * sigma, ranges)
    safe = np.where(visible & (np.abs(raw["prior"]) >= MIN_PRIOR_ODDS * EVIDENCE_SCALE), safe, 0)
    order = np.argsort(bearing)
    bounds = _FloorBounds(bearing[order], safe[order], scan.floor_position_margin, scan.floor_heading_margin)
    near = _scan_near(bearing, bearing, optics, height, far=far, image_size=scan.image_size)
    cells, columns, distance = _sector_cells(grid, pose, near=near, safe=safe, order=order, bounds=bounds)
    return (
        cells, _floor_odds(raw[columns], distance, height=height, scale=scale, resolution=grid.resolution), bounds,
        _wall_moat_cells(grid, pose, bounds, near=near, safe=safe, bearing=bearing,
                         ranges=ranges, sigma=sigma, raw=raw, stops=stops, order=order, scale=scale),
    )


def _floor_odds(raw: np.ndarray, distance: np.ndarray, *, height: float, scale: float, resolution: float) -> np.ndarray:
    sigma = (raw["sigma"] / SCALE) * (height**2 + distance**2) / height
    return _localization_weight(sigma, scale, resolution) * np.minimum(np.abs(raw["prior"]) / EVIDENCE_SCALE, A)


def _wall_moat_cells(
    grid: FloorGrid, pose: Pose, bounds: _FloorBounds, *, near: np.ndarray, safe: np.ndarray,
    bearing: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, raw: np.ndarray,
    stops: np.ndarray, order: np.ndarray, scale: float,
) -> np.ndarray:
    """Keep radial wall uncertainty out of frontier discovery."""
    prior = _localization_weight(sigma, scale, grid.resolution) * np.clip(raw["prior"] / EVIDENCE_SCALE, 0, A)
    has_wall = stops & ((prior >= MIN_PRIOR_ODDS) | (raw["odds"] > 0))
    start = np.maximum(near, np.maximum(0, safe - grid.resolution))
    end = np.where(has_wall, ranges, 0)
    moat_bounds = _FloorBounds(bounds.bearings, np.where(stops, ranges, safe)[order], bounds.position, bounds.heading)
    cells, _, _ = _segment_cells(grid, pose, bearing, start, end, bounds=moat_bounds)
    return cells


def _localization_weight(sigma: np.ndarray, scale: float, resolution: float) -> np.ndarray:
    return 1 / (1 + (sigma * scale / resolution) ** 2)


def _sector_cells(
    grid: FloorGrid, pose: Pose, *, near: np.ndarray, safe: np.ndarray, order: np.ndarray, bounds: _FloorBounds,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Fill the imaged sector between supported columns, including cells untouched by rays."""
    if len(order) <= 1:
        return _segment_cells(grid, pose, bounds.bearings, near, safe, bounds=bounds)
    extent = float(safe.max()) + grid.resolution
    if extent <= grid.resolution:
        empty = np.empty(0, dtype=int)
        return empty, empty, np.empty(0)
    lo = grid.cell(pose.x - extent, pose.z - extent)
    hi = grid.cell(pose.x + extent, pose.z + extent)
    i, j = np.ogrid[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1]
    x = (i + 0.5) * grid.resolution - grid.columns / 2 - pose.x
    z = (j + 0.5) * grid.resolution - grid.rows / 2 - pose.z
    distance = np.hypot(x, z)
    half = grid.resolution / 2
    angle = np.remainder(np.arctan2(z, x) - pose.heading + math.pi, math.tau) - math.pi
    supported = bounds.supported(angle, distance, np.hypot(np.abs(x) + half, np.abs(z) + half))
    columns = order[_nearest_column(angle[supported], bounds.bearings)]
    seen = distance[supported] >= near[columns]
    return (i * grid.shape[1] + j)[supported][seen], columns[seen], distance[supported][seen]


def _nearest_column(angles: np.ndarray, bearings: np.ndarray) -> np.ndarray:
    right = np.searchsorted(bearings, angles).clip(1, len(bearings) - 1)
    left = right - 1
    return np.where(angles - bearings[left] <= bearings[right] - angles, left, right)


def _scan_near(
    bearing: np.ndarray, columns: np.ndarray, optics: Optics, height: float, *, far: float,
    image_size: tuple[float, float] | None,
) -> np.ndarray:
    if not len(bearing):
        return np.empty(0)
    if image_size is None and len(columns):
        extent = np.max(np.abs(columns))
        image_size = (0, 1.5 * optics.focal * math.tan(extent))
    return _frustum_near(bearing, optics, height, far=far, image_size=image_size)


def _segment_cells(
    grid: FloorGrid, pose: Pose, bearings: np.ndarray, near: np.ndarray, end: np.ndarray, *,
    bounds: _FloorBounds,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Sample at half-cell steps and keep only centres inside the imaged radial span."""
    step = grid.resolution / 2
    counts = np.ceil(np.maximum(end - near, 0) / step).astype(int)
    owners = np.repeat(np.arange(len(bearings)), counts)
    offsets = np.arange(len(owners)) - np.repeat(np.cumsum(counts) - counts, counts)
    xy = pose.points(_polar(bearings[owners], near[owners] + offsets * step))
    i, j, inside = grid.cells(*xy.T)
    x = (i + 0.5) * grid.resolution - grid.columns / 2 - pose.x
    z = (j + 0.5) * grid.resolution - grid.rows / 2 - pose.z
    distance = np.hypot(x, z)
    # A selected floor square extends beyond its centre toward the departure.
    far_corner = np.hypot(np.abs(x) + step, np.abs(z) + step)
    keep = inside & (distance >= near[owners]) & (far_corner <= end[owners])
    if len(owners):
        angle = np.remainder(np.arctan2(z, x) - pose.heading + math.pi, math.tau) - math.pi
        keep &= bounds.supported(angle, distance, far_corner)
    return np.ravel_multi_index((i[keep], j[keep]), grid.shape), owners[keep], distance[keep]


def _bracket_limit(angle: np.ndarray, bearings: np.ndarray, limits: np.ndarray) -> np.ndarray:
    right = np.searchsorted(bearings, angle)
    before = limits[np.maximum(right - 1, 0)]
    after = limits[np.minimum(right, len(limits) - 1)]
    return np.minimum(before, after)


def _project_prior(grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *, scale: float, fusion: Fusion) -> None:
    """Place calibrated boundary proposals without treating them as confirmed structure."""
    # Midpoints interpolate only adjacent departures. Interpolation carries the
    # weaker prior and no independent parallax likelihood.
    joined = np.flatnonzero(ends.joins)
    prior_xy = np.concatenate((xy, (xy[joined] + xy[joined + 1]) / 2))
    sigma = np.concatenate((ends.sigma, np.maximum(ends.sigma[joined], ends.sigma[joined + 1])))
    log_odds = np.concatenate((raw["prior"], np.minimum(raw["prior"][joined], raw["prior"][joined + 1])))
    prior_w = _localization_weight(sigma, scale, grid.resolution)
    i, j, inside = grid.cells(*prior_xy.T)
    prior_odds = (prior_w * np.clip(log_odds / EVIDENCE_SCALE, 0, A)).astype(fusion.prior.dtype)
    stronger = inside & (prior_odds > fusion.prior[i, j])
    fusion.sigma[i[stronger], j[stronger]] = np.nan
    np.maximum.at(fusion.prior, (i[inside], j[inside]), prior_odds[inside])
    supports = inside & (prior_odds == fusion.prior[i, j])
    np.fmin.at(fusion.sigma, (i[supports], j[supports]), sigma[supports])

def _add_parallax(cells: np.ndarray, odds: np.ndarray, weight: np.ndarray, fusion: Fusion) -> None:
    """Average same-pair samples in one cell before adding independent frame pairs."""
    if not len(weight):
        return
    use = weight > 0
    unique, index, counts = np.unique(cells[use], return_inverse=True, return_counts=True)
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
