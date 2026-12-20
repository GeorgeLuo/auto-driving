"""Regenerate the floor belief from quantized rays at the current Place poses."""

from __future__ import annotations

import math
from dataclasses import dataclass, field, fields, replace

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid
from implementations.decision_cycle.perception.shared.spatial_understanding.values import BoundaryPrior, Optics

from .motion import Pose, TrackBearings, relevel, rotation
from .parallax import A, B, FLAT, VERIFIED, W_min, Samples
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
    safe = floor_limit(columns.ranges, columns.sigma, columns.stops, scale)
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


def floor_limit(ranges: np.ndarray, sigma: np.ndarray, stops: np.ndarray, scale: float) -> np.ndarray:
    """Claim floor along a column up to its departure less two standard deviations, or to its range if it has none."""
    return np.where(stops, ranges - 2 * scale * sigma, ranges)


@dataclass(frozen=True, eq=False)
class ScanProjection:
    """A stored scan's departure columns on the ground plane: one projection for walls, floor and visibility."""

    raw: np.ndarray
    bearing: np.ndarray
    elevation: np.ndarray
    angular_sigma: np.ndarray
    ranges: np.ndarray
    sigma: np.ndarray
    visible: np.ndarray
    stops: np.ndarray

    def floor_limit(self, scale: float) -> np.ndarray:
        """Floor claimed per column. A column whose prior is too weak to place a boundary claims none."""
        safe = floor_limit(self.ranges, self.sigma, self.stops, scale)
        return np.where(self.visible & (np.abs(self.raw["prior"]) >= MIN_PRIOR_ODDS * EVIDENCE_SCALE), safe, 0)


def project_scan(scan: Scan, height: float, optics: Optics, *, far: float) -> ScanProjection:
    raw = np.frombuffer(scan.rays, dtype=RAY)
    bearing, elevation = ray_angles(raw, scan.optics, optics)
    angular_sigma = raw["sigma"] / SCALE
    ranges, sigma, capped = _intersect(elevation, angular_sigma, raw["prior"], height=height, far=far)
    visible = (raw["kind"] != MISSING) & (elevation > 0)
    return ScanProjection(raw, bearing, elevation, angular_sigma, ranges, sigma, visible,
                          visible & (raw["prior"] > 0) & ~capped)


@dataclass(frozen=True, eq=False)
class Endpoints:
    """Associate each reprojected stop with its original ray and uncertainty."""

    points: np.ndarray
    sigma: np.ndarray
    indices: np.ndarray
    joins: np.ndarray


def endpoints(scan: Scan, height: float, optics: Optics, *, far: float) -> Endpoints:
    p = project_scan(scan, height, optics, far=far)
    stops = np.flatnonzero(p.stops)
    joins = (np.diff(stops) == 1) & (np.abs(np.diff(p.ranges[stops])) <= MAX_JUMP)
    return Endpoints(_polar(p.bearing[stops], p.ranges[stops]), p.sigma[stops], stops, joins)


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
    # Cells holding a departure seen within the stop range. Only hypothetical view gain stops at them
    # (pipeline.RayMap.ray_stop); navigation, standable and the envelope never read this mask.
    ray_stop: np.ndarray
    # Cells left unknown whose centre lay inside a scan's supported floor sector. Only frontier gain counting
    # skips them (pipeline.RayMap.gain_seen); they never occlude and nothing else reads them.
    gain_seen: np.ndarray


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
    ray_stop: np.ndarray
    gain_seen: np.ndarray

    @classmethod
    def empty(cls, shape: tuple[int, int]) -> Fusion:
        return cls(np.zeros(shape, np.float32), np.zeros(shape, np.float32), np.full(shape, np.nan, np.float32),
                   np.zeros(shape, np.float32), np.zeros(shape, np.float32),
                   np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, np.float32),
                   np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, bool))

    def _sliced(self, sl: tuple[slice, slice] | None) -> dict[str, np.ndarray]:
        names = ("prior", "prior_floor", "sigma", "parallax", "weight",
                 "traversed", "centres", "contact", "imaged_floor", "wall_moat", "ray_stop", "gain_seen")
        return {name: getattr(self, name) if sl is None else getattr(self, name)[sl] for name in names}

    def observations(self, bounds: tuple[int, int, int, int] | None = None) -> Observations:
        """Add weighted source log odds and preserve the winning source's provenance."""
        shape = self.prior.shape
        if bounds is not None and (bounds[0] >= bounds[1] or bounds[2] >= bounds[3]):
            return _empty_observations(shape)
        sl = None if bounds is None else (slice(bounds[0], bounds[1]), slice(bounds[2], bounds[3]))
        local = _local_observations(self._sliced(sl))
        return local if sl is None else _expand_observations(shape, sl, local)

    def copy(self) -> Fusion:
        return Fusion(*(getattr(self, item.name).copy() for item in fields(self)))


def _local_observations(d: dict[str, np.ndarray]) -> Observations:
    parallax = np.clip(d["parallax"], 2 * B, 2 * A)
    net_prior = np.maximum(0.0, d["prior"] - d["prior_floor"])
    odds = net_prior + parallax + (8 * A) * d["contact"] - (3 * A) * d["traversed"]
    verified = (odds > A) & ((parallax > A) | (d["contact"] > 0))
    prior = (odds >= MIN_PRIOR_ODDS) & (net_prior >= MIN_PRIOR_ODDS) & ~verified
    floor = (odds < B) & (parallax < B) & (d["weight"] > W_min) & ~verified
    footprint = (odds < B) & d["traversed"] & ~verified
    prior_free = d["imaged_floor"] & ~(verified | prior | floor | footprint)
    return Observations(
        floor, verified, np.where(prior, d["sigma"], np.nan), footprint,
        prior & (d["weight"] == 0), d["centres"] & ~verified, prior_free,
        d["wall_moat"] & ~(verified | prior | floor | footprint | prior_free),
        # A contact-free footprint covered the cell, so no wall face stands there.
        d["ray_stop"] & ~d["traversed"],
        d["gain_seen"] & ~(verified | prior | floor | footprint | prior_free),
    )


def _empty_observations(shape: tuple[int, int]) -> Observations:
    return Observations(
        np.zeros(shape, bool), np.zeros(shape, bool), np.full(shape, np.nan, np.float32),
        np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, bool),
        np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, bool), np.zeros(shape, bool),
    )


def _expand_observations(shape: tuple[int, int], sl: tuple[slice, slice], local: Observations) -> Observations:
    out = _empty_observations(shape)
    for item in fields(Observations):
        getattr(out, item.name)[sl] = getattr(local, item.name)
    return out


@dataclass(frozen=True, eq=False)
class MappedFloor:
    """Read the fused map at points in the place-0 frame.

    The map keeps every scan it has fused, so it remembers floor that the scans
    retained near the vehicle no longer show.
    """

    grid: FloorGrid
    observations: Observations

    def at(self, points: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        """Whether each point is mapped floor, and whether that floor was driven over or verified by floor tracks."""
        i, j, inside = self.grid.cells(points[:, 0], points[:, 1])
        seen = self.observations
        clear = inside & ~seen.verified[i, j] & np.isnan(seen.prior_sigma[i, j])
        verified = clear & (seen.free[i, j] | seen.footprint[i, j])
        return verified | (clear & seen.prior_free[i, j]), verified


_Margins = tuple[float, float]
_ScanEntry = tuple[Pose, Scan, _Margins | None]


def covariance_margins(covariance: tuple[float, ...] | np.ndarray) -> _Margins:
    """Two-sigma translation and heading of the owning place."""
    matrix = np.asarray(covariance).reshape(3, 3)
    return (2 * math.sqrt(max(0.0, float(np.linalg.eigvalsh(matrix[:2, :2])[-1]))),
            2 * math.sqrt(max(0.0, float(matrix[2, 2]))))


@dataclass(frozen=True, eq=False)
class FusionCache:
    """Hold the fused cells of every scan fused so far, so each tick adds only what changed.

    A scan dropped from the Places keeps its cells here; rebuilding from the
    Places recovers only the scans still retained.
    A cache is never changed once returned: extending it copies the arrays.
    """

    meta: tuple
    entries: tuple[_ScanEntry, ...]
    fusion: Fusion
    observations: Observations
    memo: dict
    bounds: tuple[int, int, int, int] | None = None

    @classmethod
    def empty(cls, meta: tuple, shape: tuple[int, int]) -> FusionCache:
        """A cache that has fused nothing yet."""
        return cls(meta, (), Fusion.empty(shape), _empty_observations(shape), {}, (0, 0, 0, 0))


def project(
    grid: FloorGrid, places: tuple[Keyframe, ...], *, height: float | None, optics: Optics | None,
    far: float, radius: float, scale: float = 1.0, place_relative: bool = False, stop_range: float = 0.0,
    gain_floor: bool = False,
) -> Observations:
    """Derive temporary cells from polar evidence at the current height and optics.

    Geometry is relinearized. The stored likelihoods and angular deviations
    still describe each acquisition, so this is cheaper than re-running the
    two-frame fit for every acquired pair after an optics update.
    """
    return project_incremental(None, grid, places, height=height, optics=optics, far=far, radius=radius,
                               scale=scale, place_relative=place_relative, stop_range=stop_range,
                               gain_floor=gain_floor)[0]


def project_incremental(
    cache: FusionCache | None, grid: FloorGrid, places: tuple[Keyframe, ...], *, height: float | None,
    optics: Optics | None, far: float, radius: float, scale: float = 1.0, place_relative: bool = False,
    stop_range: float = 0.0, gain_floor: bool = False,
) -> tuple[Observations, FusionCache]:
    """Fuse each retained scan once, starting from ``cache`` while the geometry is unchanged.

    A scan's cells depend only on its own rays, its Place pose and the acquisition
    geometry, so they are computed once, and the order scans are fused in does not
    matter. A new scan, or a footprint that grows, only sets more cells. A scan
    dropped from the retained window keeps the cells it added, so the map does not
    forget what it saw. Changing the geometry replays the scans still retained.
    Places keep the pose they were created with; a scan under a different pose is
    fused as a new scan. Departures seen no farther than ``stop_range`` are kept as
    ``ray_stop`` cells; the default records none. ``gain_floor`` also keeps cells whose centre,
    not whole square, lay in a supported floor sector as ``gain_seen``; the default records none.
    """
    meta = (grid, height, optics, far, radius, scale, place_relative, stop_range, gain_floor)
    place_margins = [covariance_margins(place.covariance) if place_relative else None for place in places]
    entries = tuple((place.pose, scan, margins)
                    for place, margins in zip(places, place_margins, strict=True) for scan in place.scans)
    base = cache if cache is not None and cache.meta == meta else FusionCache.empty(meta, grid.shape)
    added, grown = _unfused(base.entries, entries)
    memo = base.memo
    if not added and not _footprints_add(base.fusion, memo, grid, grown, radius):
        return base.observations, replace(base, entries=entries)
    fusion = base.fusion.copy()
    active_bounds = _open_bounds(base.bounds, grid.shape)
    setting = (grid, height, optics, far, radius, scale, stop_range, gain_floor)
    for place_pose, scan, _ in grown:
        _apply_footprint(fusion, memo, grid, place_pose=place_pose, scan=scan, radius=radius, bounds=active_bounds)
    for place_pose, scan, place_margins in added:
        _apply_scan(fusion, memo, place_pose, scan=scan, setting=setting, bounds=active_bounds,
                    place_margins=place_margins)
    if len(memo) > 3 * len(entries) + 64:
        live = {key for entry in entries for key in _memo_keys(*entry)}
        memo = {key: value for key, value in memo.items() if key in live}
    frozen_bounds: tuple[int, int, int, int] | None = None
    if active_bounds is not None:
        frozen_bounds = ((0, 0, 0, 0) if active_bounds[0] >= active_bounds[1] or active_bounds[2] >= active_bounds[3]
                         else (active_bounds[0], active_bounds[1], active_bounds[2], active_bounds[3]))
    observations = fusion.observations(frozen_bounds)
    return observations, FusionCache(meta, entries, fusion, observations, memo, frozen_bounds)


def _fused_key(place_pose: Pose, scan: Scan, place_margins: _Margins | None) -> tuple:
    """Name a retained scan by where and when it was acquired; growing its footprint keeps the name."""
    return place_pose, scan.pose, scan.tick, place_margins


def _unfused(
    fused: tuple[_ScanEntry, ...], entries: tuple[_ScanEntry, ...],
) -> tuple[list[_ScanEntry], list[_ScanEntry]]:
    """Split the retained scans into those not fused yet and fused ones whose footprint has since grown."""
    before = {_fused_key(*entry): entry[1] for entry in fused}
    added, grown = [], []
    for entry in entries:
        previous = before.get(_fused_key(*entry))
        _, scan, _ = entry
        if previous is None:
            added.append(entry)
        elif previous.footprint is not scan.footprint:
            grown.append(entry)
    return added, grown


def _footprints_add(
    fusion: Fusion, memo: dict, grid: FloorGrid, grown: list[_ScanEntry], radius: float,
) -> bool:
    """Whether any grown footprint covers cells the fusion has not yet marked traversed."""
    return any(_footprint_adds(fusion, memo, grid, place_pose=pose, scan=scan, radius=radius) for pose, scan, _ in grown)


def _open_bounds(bounds: tuple[int, int, int, int] | None, shape: tuple[int, int]) -> list[int] | None:
    """Resume tracking the region the fused cells cover; an empty region starts from nothing."""
    if bounds is None:
        return None
    return [shape[0], 0, shape[1], 0] if bounds == (0, 0, 0, 0) else list(bounds)


def _memo_keys(place_pose: Pose, scan: Scan, place_margins: _Margins | None = None) -> tuple[tuple, tuple, tuple]:
    where = (place_pose, scan.pose)
    return (("rays", id(scan.rays), id(scan.floor_rays), where, place_margins), ("footprint", id(scan.footprint), where),
            ("contacts", id(scan.contacts), where))


def _cached(memo: dict, key: tuple, anchor: tuple, build):
    """Reuse a scan's cells while the byte strings they were computed from are still the same objects."""
    found = memo.get(key)
    if found is None or any(a is not b for a, b in zip(found[0], anchor, strict=True)):
        found = (anchor, build())
        memo[key] = found
    return found[1]


def _expand_bounds(bounds: list[int] | None, cells: np.ndarray, ncols: int) -> None:
    if bounds is None or not len(cells):
        return
    rows = cells // ncols
    cols = cells % ncols
    bounds[0] = min(bounds[0], int(rows.min()))
    bounds[1] = max(bounds[1], int(rows.max()) + 1)
    bounds[2] = min(bounds[2], int(cols.min()))
    bounds[3] = max(bounds[3], int(cols.max()) + 1)


def _apply_scan(
    fusion: Fusion, memo: dict, place_pose: Pose, *, scan: Scan, setting: tuple,
    bounds: list[int] | None = None, place_margins: _Margins | None = None,
) -> None:
    grid, height, optics, far, radius, scale, stop_range, gain_floor = setting
    rays_key, _, contacts_key = _memo_keys(place_pose, scan, place_margins)
    ncols = grid.shape[1]

    def acquired() -> Pose:
        return place_pose.compose(scan.pose)

    if height is not None and optics is not None:
        rays = _cached(memo, rays_key, (scan.rays, scan.floor_rays), lambda: _ray_cells(
            grid, scan, acquired(), height=height, optics=optics, far=far, scale=scale,
            place_margins=place_margins, stop_range=stop_range, gain_floor=gain_floor))
        _apply_rays(fusion, rays, bounds, ncols)
    _apply_footprint(fusion, memo, grid, place_pose=place_pose, scan=scan, radius=radius, bounds=bounds)
    contact = _cached(memo, contacts_key, (scan.contacts,), lambda: _contact_cells(grid, scan, acquired(), radius))
    if contact is not None:
        np.maximum.at(fusion.contact.ravel(), *contact)
        _expand_bounds(bounds, contact[0], ncols)


def _footprint_adds(
    fusion: Fusion, memo: dict, grid: FloorGrid, *, place_pose: Pose, scan: Scan, radius: float,
) -> bool:
    _, footprint_key, _ = _memo_keys(place_pose, scan)
    cells = _cached(memo, footprint_key, (scan.footprint,), lambda: _footprint_cells(
        grid, scan, place_pose.compose(scan.pose), radius))
    if cells is None:
        return False
    certified, centres = cells
    return not (fusion.traversed.ravel()[certified].all() and fusion.centres.ravel()[centres].all())


def _apply_footprint(
    fusion: Fusion, memo: dict, grid: FloorGrid, *, place_pose: Pose, scan: Scan, radius: float,
    bounds: list[int] | None = None,
) -> None:
    _, footprint_key, _ = _memo_keys(place_pose, scan)
    cells = _cached(memo, footprint_key, (scan.footprint,), lambda: _footprint_cells(
        grid, scan, place_pose.compose(scan.pose), radius))
    if cells is not None:
        certified, centres = cells
        fusion.traversed.ravel()[certified] = True
        fusion.centres.ravel()[centres] = True
        ncols = grid.shape[1]
        _expand_bounds(bounds, certified, ncols)
        _expand_bounds(bounds, centres, ncols)


def _apply_prior_cells(fusion: Fusion, prior: tuple, bounds: list[int] | None, ncols: int) -> None:
    prior_cells, prior_odds, prior_sigma = prior
    if not len(prior_cells):
        return
    flat, sigma = fusion.prior.ravel(), fusion.sigma.ravel()
    sigma[prior_cells[prior_odds > flat[prior_cells]]] = np.nan
    np.maximum.at(flat, prior_cells, prior_odds)
    supports = prior_odds == flat[prior_cells]
    np.fmin.at(sigma, prior_cells[supports], prior_sigma[supports])
    _expand_bounds(bounds, prior_cells, ncols)


def _apply_rays(fusion: Fusion, cells: tuple, bounds: list[int] | None = None, ncols: int = 0) -> None:
    prior, (imaged, imaged_odds, moat), (unique, odds, weight), stops, centred = cells
    _apply_prior_cells(fusion, prior, bounds, ncols)
    fusion.ray_stop.ravel()[stops] = True
    fusion.gain_seen.ravel()[centred] = True
    np.maximum.at(fusion.prior_floor.ravel(), imaged, imaged_odds)
    fusion.imaged_floor.ravel()[imaged] = True
    fusion.wall_moat.ravel()[moat] = True
    fusion.parallax.ravel()[unique] += odds
    fusion.weight.ravel()[unique] += weight
    for indices in (imaged, moat, unique, stops, centred):
        _expand_bounds(bounds, indices, ncols)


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
    place_margins: _Margins | None = None,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """Share the production floor projections with diagnostics in flat grid indices."""
    prior_cells, prior_odds, bounds, moat = _imaged_floor(
        grid, scan, pose, height=height, optics=optics, far=far, scale=scale, place_margins=place_margins,
    )
    floor = np.frombuffer(scan.floor_rays, dtype=FLOOR_RAY)
    bearing, elevation = ray_angles(floor, scan.floor_optics, optics)
    distance = height / np.maximum(np.tan(elevation), 1e-6)
    valid = (elevation > 0) & (distance <= far) & (floor["odds"] < 0) & (floor["weight"] > 0)
    near = _scan_near(bearing, bounds.bearings, optics, height, far=far, image_size=scan.image_size)
    floor_cells, tracks, _ = _segment_cells(grid, pose, bearing, near, np.where(valid, distance, 0), bounds=bounds)
    return prior_cells, prior_odds, floor_cells, floor[tracks], moat


def _imaged_floor(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, far: float, scale: float,
    place_margins: _Margins | None = None,
) -> tuple[np.ndarray, np.ndarray, _FloorBounds, np.ndarray]:
    """Project each visible column up to its conservative departure range."""
    p, safe, order, bounds, near = _floor_sector(scan, height=height, optics=optics, far=far, scale=scale,
                                                 place_margins=place_margins)
    cells, columns, distance = _sector_cells(grid, pose, near=near, safe=safe, order=order, bounds=bounds)
    return (
        cells, _floor_odds(p.raw[columns], distance, height=height, scale=scale, resolution=grid.resolution), bounds,
        _wall_moat_cells(grid, pose, bounds, near=near, safe=safe, bearing=p.bearing,
                         ranges=p.ranges, sigma=p.sigma, raw=p.raw, stops=p.stops, order=order, scale=scale),
    )


def _floor_sector(
    scan: Scan, *, height: float, optics: Optics, far: float, scale: float, place_margins: _Margins | None,
) -> tuple[ScanProjection, np.ndarray, np.ndarray, _FloorBounds, np.ndarray]:
    """A scan's columns, conservative floor limits, bearing order, pose-margined bounds and frustum near limits."""
    p = project_scan(scan, height, optics, far=far)
    safe = p.floor_limit(scale)
    order = np.argsort(p.bearing)
    position, heading = scan.floor_position_margin, scan.floor_heading_margin
    if place_margins is not None:
        # The scan and its place share the accumulated drift up to their common point.
        place_position, place_heading = place_margins
        position = math.sqrt(abs(position ** 2 - place_position ** 2))
        heading = math.sqrt(abs(heading ** 2 - place_heading ** 2))
    bounds = _FloorBounds(p.bearing[order], safe[order], position, heading)
    near = _scan_near(p.bearing, p.bearing, optics, height, far=far, image_size=scan.image_size)
    return p, safe, order, bounds, near


def centre_imaged_cells(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, far: float, scale: float,
    place_margins: _Margins | None = None,
) -> np.ndarray:
    """Cells whose centre lay inside this scan's supported floor sector, as flat grid indices.

    The same acquired pose, conservative column limits (departure less two sigma, none for a column without
    boundary evidence), pose margins, depth-discontinuity rule, fan edges and frustum near limit as the imaged
    floor, but tested at the cell centre instead of its far corner. A single column supports no sector, so it
    yields none. These cells are floor the scan imaged; they are not a whole verified square.
    """
    _, safe, order, bounds, near = _floor_sector(scan, height=height, optics=optics, far=far, scale=scale,
                                                 place_margins=place_margins)
    if len(order) <= 1:
        return np.empty(0, dtype=int)
    return _sector_cells(grid, pose, near=near, safe=safe, order=order, bounds=bounds, corner=False)[0]


def _floor_odds(raw: np.ndarray, distance: np.ndarray, *, height: float, scale: float, resolution: float) -> np.ndarray:
    sigma = (raw["sigma"] / SCALE) * (height**2 + distance**2) / height
    return _localization_weight(sigma, scale, resolution) * np.minimum(np.abs(raw["prior"]) / EVIDENCE_SCALE, A)


def _moat_sector_cells(
    grid: FloorGrid, pose: Pose, moat_bounds: _FloorBounds, *,
    has_wall: np.ndarray, start: np.ndarray, end: np.ndarray, order: np.ndarray,
) -> np.ndarray:
    extent = float(end.max()) + grid.resolution
    if extent <= grid.resolution:
        return np.empty(0, dtype=int)
    lo, hi = grid.cell(pose.x - extent, pose.z - extent), grid.cell(pose.x + extent, pose.z + extent)
    i, j = np.ogrid[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1]
    x = (i + 0.5) * grid.resolution - grid.columns / 2 - pose.x
    z = (j + 0.5) * grid.resolution - grid.rows / 2 - pose.z
    distance = np.hypot(x, z)
    angle = np.remainder(np.arctan2(z, x) - pose.heading + math.pi, math.tau) - math.pi
    supported = moat_bounds.supported(angle, distance, distance)
    columns = order[_nearest_column(angle[supported], moat_bounds.bearings)]
    return (i * grid.shape[1] + j)[supported][has_wall[columns] & (distance[supported] >= start[columns])]


def _wall_moat_cells(
    grid: FloorGrid, pose: Pose, bounds: _FloorBounds, *, near: np.ndarray, safe: np.ndarray,
    bearing: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, raw: np.ndarray,
    stops: np.ndarray, order: np.ndarray, scale: float,
) -> np.ndarray:
    """Keep radial wall uncertainty out of frontier discovery with a gap-free 2D sector band."""
    prior = _localization_weight(sigma, scale, grid.resolution) * np.clip(raw["prior"] / EVIDENCE_SCALE, 0, A)
    stop_parallax = (
        _localization_weight(sigma, scale, 2 * grid.resolution) * np.maximum(raw["odds"] / EVIDENCE_SCALE, 0.0)
    )
    has_wall = stops & ((prior >= MIN_PRIOR_ODDS) | (stop_parallax >= MIN_PRIOR_ODDS))
    if not has_wall.any():
        return np.empty(0, dtype=int)
    start = np.maximum(near, np.maximum(0.0, safe - bounds.position - 2 * grid.resolution))
    end = np.where(has_wall, ranges + grid.resolution, 0.0)
    moat_bounds = _FloorBounds(bounds.bearings, np.where(has_wall, ranges + grid.resolution, safe)[order], 0.0, 0.0)
    if len(order) <= 1:
        return _segment_cells(grid, pose, bearing, start, end, bounds=moat_bounds)[0]
    return _moat_sector_cells(grid, pose, moat_bounds, has_wall=has_wall, start=start, end=end, order=order)


def _localization_weight(sigma: np.ndarray, scale: float, resolution: float) -> np.ndarray:
    return 1 / (1 + (sigma * scale / resolution) ** 2)


def _sector_cells(
    grid: FloorGrid, pose: Pose, *, near: np.ndarray, safe: np.ndarray, order: np.ndarray, bounds: _FloorBounds,
    corner: bool = True,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Fill the imaged sector between supported columns, including cells untouched by rays.

    A cell counts when its far corner is supported; with ``corner`` false, when its centre is.
    """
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
    supported = bounds.supported(angle, distance, np.hypot(np.abs(x) + half, np.abs(z) + half) if corner else distance)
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


def _parallax_cells(
    grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *,
    floor_cells: np.ndarray, tracks: np.ndarray, scale: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    i, j, inside = grid.cells(*xy.T)
    inside &= raw["odds"] > 0
    stop_weight = _localization_weight(ends.sigma[inside], scale, 2 * grid.resolution)
    cells = np.concatenate((np.ravel_multi_index((i[inside], j[inside]), grid.shape), floor_cells))
    odds = np.concatenate((raw["odds"][inside] * stop_weight, tracks["odds"])) / EVIDENCE_SCALE
    weight = np.concatenate((raw["weight"][inside] * stop_weight, tracks["weight"])) / EVIDENCE_SCALE
    use = weight > 0
    unique, index, counts = np.unique(cells[use], return_inverse=True, return_counts=True)
    return unique, np.bincount(index, weights=odds[use]) / counts, np.bincount(index, weights=weight[use]) / counts


def _ray_cells(
    grid: FloorGrid, scan: Scan, pose: Pose, *, height: float, optics: Optics, far: float, scale: float,
    place_margins: _Margins | None = None, stop_range: float = 0.0, gain_floor: bool = False,
) -> tuple[tuple, tuple, tuple, np.ndarray, np.ndarray]:
    """One scan's prior, imaged-floor, parallax, near-departure and centre-imaged cells, as flat grid indices."""
    ends = endpoints(scan, height, optics, far=far)
    raw = np.frombuffer(scan.rays, dtype=RAY)[ends.indices]
    xy = pose.points(ends.points)
    prior = _prior_cells(grid, ends, raw, xy, scale=scale)
    imaged, imaged_odds, floor_cells, tracks, moat = floor_contributions(
        grid, scan, pose, height=height, optics=optics, far=far, scale=scale, place_margins=place_margins,
    )
    parallax = _parallax_cells(grid, ends, raw, xy, floor_cells=floor_cells, tracks=tracks, scale=scale)
    stops = _stop_cells(grid, ends, raw, pose.points(_far_bound(ends, scale)), stop_range=stop_range)
    centred = (centre_imaged_cells(grid, scan, pose, height=height, optics=optics, far=far, scale=scale,
                                   place_margins=place_margins) if gain_floor else np.empty(0, dtype=int))
    return prior, (imaged, imaged_odds.astype(np.float32), moat), parallax, stops, centred


def _far_bound(ends: Endpoints, scale: float) -> np.ndarray:
    """Each departure moved out along its column to its range plus two standard deviations, in the scan frame.

    ``floor_limit`` claims floor only to the range less two deviations; the band between that and the far bound
    is ambiguous floor. A gain-only face stops hypothetical rays at the far bound, so it never removes that band.
    """
    reach = np.hypot(*ends.points.T)
    grow = (reach + 2 * scale * ends.sigma) / np.maximum(reach, 1e-9)
    return ends.points * grow[:, None]


def _stop_cells(grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *, stop_range: float) -> np.ndarray:
    """Cells where this scan saw the floor end at a wall face: parallax-verified at any range, else no farther than
    ``stop_range``.

    ``xy`` places each face (``_far_bound``); the range test reads the measured departure in ``ends``.

    A departure is a wall face when its column carries enough boundary evidence to bound the
    imaged floor (``ScanProjection.floor_limit``) and parallax has not shown it moving with the
    floor (``FLAT``, as in ``contour``). Parallax that has shown it standing up (``VERIFIED``) makes it a
    supported obstacle wherever it was measured. A departure parallax has not resolved (``PRIOR``) is ambiguous
    beyond ``stop_range`` (a floor texture edge reads the same), so it stops no gain ray there. The localization
    weight that keeps a distant face out of the prior does not apply. ``stop_range`` 0 (the clearance fusion's
    default) records no face at all. Two faces join
    only where ``endpoints`` joins them (adjacent columns, depth continuous within ``MAX_JUMP``);
    every cell the measured segment between them passes through is a face cell, so a
    hypothetical ray cannot pass between the samples. Unsupported columns and jambs are never bridged.
    """
    face = ((raw["prior"] >= MIN_PRIOR_ODDS * EVIDENCE_SCALE) & (raw["kind"] != FLAT)
            & ((np.hypot(*ends.points.T) <= stop_range) | ((raw["kind"] == VERIFIED) & (stop_range > 0))))
    joined = np.flatnonzero(ends.joins & face[:-1] & face[1:])
    i, j, inside = grid.cells(*xy[face].T)
    cells = [np.ravel_multi_index((i[inside], j[inside]), grid.shape)]
    cells.extend(segment_cells(grid, xy[k], xy[k + 1]) for k in joined)
    return np.unique(np.concatenate(cells)) if len(cells) > 1 else cells[0]


def segment_cells(grid: FloorGrid, a: np.ndarray, b: np.ndarray) -> np.ndarray:
    """Flat indices of every in-grid cell the segment from ``a`` to ``b`` passes through (both ends included).

    The segment is split at each grid line it crosses; the cell holding each piece's midpoint is one it passes
    through. Touching a corner alone enters neither side cell.
    """
    origin = np.array((grid.columns / 2, grid.rows / 2))
    p0, p1 = (np.asarray(a, float) + origin) / grid.resolution, (np.asarray(b, float) + origin) / grid.resolution
    cuts = [np.array((0.0, 1.0))]
    for axis in (0, 1):
        lo, hi = sorted((p0[axis], p1[axis]))
        lines = np.arange(math.floor(lo) + 1, math.ceil(hi))
        if lines.size and p1[axis] != p0[axis]:
            cuts.append((lines - p0[axis]) / (p1[axis] - p0[axis]))
    t = np.unique(np.clip(np.concatenate(cuts), 0.0, 1.0))
    mids = np.concatenate(((0.0,), (t[:-1] + t[1:]) / 2, (1.0,)))
    points = p0 + (p1 - p0) * mids[:, None]
    i, j = np.floor(points[:, 0]).astype(np.int64), np.floor(points[:, 1]).astype(np.int64)
    nx, nz = grid.shape
    inside = (i >= 0) & (i < nx) & (j >= 0) & (j < nz)
    return np.unique(i[inside] * nz + j[inside])


def _prior_cells(grid: FloorGrid, ends: Endpoints, raw: np.ndarray, xy: np.ndarray, *, scale: float) -> tuple:
    """Place calibrated boundary proposals without treating them as confirmed structure."""
    # Midpoints interpolate only adjacent departures. Interpolation carries the
    # weaker prior and no independent parallax likelihood.
    joined = np.flatnonzero(ends.joins)
    prior_xy = np.concatenate((xy, (xy[joined] + xy[joined + 1]) / 2))
    sigma = np.concatenate((ends.sigma, np.maximum(ends.sigma[joined], ends.sigma[joined + 1])))
    log_odds = np.concatenate((raw["prior"], np.minimum(raw["prior"][joined], raw["prior"][joined + 1])))
    i, j, inside = grid.cells(*prior_xy.T)
    odds = (_localization_weight(sigma, scale, grid.resolution)
            * np.clip(log_odds / EVIDENCE_SCALE, 0, A)).astype(np.float32)
    return (np.ravel_multi_index((i[inside], j[inside]), grid.shape), odds[inside],
            sigma[inside].astype(np.float32))


def _disk_stencil(grid: FloorGrid, positions: np.ndarray, radius: float) -> np.ndarray:
    offsets = np.arange(-math.ceil(radius / grid.resolution), math.ceil(radius / grid.resolution) + 1)
    axes = np.meshgrid(offsets, offsets, indexing="ij")
    centres = (positions + np.array((grid.columns, grid.rows)) / 2) / grid.resolution
    i, j = np.floor(centres).astype(int).T
    a, b = i[:, None, None] + axes[0], j[:, None, None] + axes[1]
    dx = np.abs(a + 0.5 - centres[:, 0, None, None]) * grid.resolution + grid.resolution / 2
    dz = np.abs(b + 0.5 - centres[:, 1, None, None]) * grid.resolution + grid.resolution / 2
    nx, nz = grid.shape
    inside = (np.hypot(dx, dz) <= radius) & (a >= 0) & (a < nx) & (b >= 0) & (b < nz)
    return np.unique(a[inside] * nz + b[inside])


def _footprint_cells(grid: FloorGrid, scan: Scan, pose: Pose, radius: float) -> tuple[np.ndarray, np.ndarray] | None:
    """Cells wholly inside the contact-free footprint of the poses a scan recorded, and the pose cells."""
    local = np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE
    if not len(local):
        return None
    positions = pose.points(local)
    ci, cj, centred = grid.cells(*positions.T)
    return _disk_stencil(grid, positions, radius), np.ravel_multi_index((ci[centred], cj[centred]), grid.shape)


def _contact_cells(grid: FloorGrid, scan: Scan, pose: Pose, radius: float) -> tuple[np.ndarray, np.ndarray] | None:
    contact = np.frombuffer(scan.contacts, dtype="<i2").reshape(-1, 2) / SCALE
    if not len(contact):
        return None
    xy = pose.points(_polar(contact[:, 0], np.full(len(contact), radius)))
    i, j, inside = grid.cells(*xy.T)
    return np.ravel_multi_index((i[inside], j[inside]), grid.shape), contact[inside, 1].astype(np.float32)
