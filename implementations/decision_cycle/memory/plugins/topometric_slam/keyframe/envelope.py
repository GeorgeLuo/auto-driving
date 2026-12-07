"""Build the local clearance envelope directly from retained angular observations."""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from typing import NamedTuple

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, EpistemicNeed
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

from .motion import Pose, rotation
from .parallax import A, B, FLAT, VERIFIED, W_min
from .raster import (
    EVIDENCE_SCALE, FLOOR_RAY, RAY, SCALE,
    Keyframe, MappedFloor, Scan, _FloorBounds, _localization_weight, _nearest_column, _scan_near, endpoints, project_scan,
    ray_angles,
)

ENVELOPE_BEARINGS = 72
SIGMA, MAX_VERIFIED_SIGMA = 0.01, 0.15
POLAR_RADIAL_BIN = 0.05
VIS_POS_DEDUP, VIS_YAW_DEDUP = 0.20, 0.45
MAX_VIS_VIEWS, MAX_FLOOR_TRACK_SCANS = 16, 8
FOOTPRINT_BIN = 0.02
SWEEP_GAP_TAU, SWEEP_ROOM_TAU, SWEEP_SECTOR = 0.12, 0.08, math.pi / 12
OBSTACLE_PAD = 0.025 * math.sqrt(0.5)
FLOOR_PAD = OBSTACLE_PAD
# The map's floor counts near the vehicle, where the camera cannot see beside or
# behind it. Within this range (action-seconds, like every distance here) the
# bearing samples are closer together than the map's cells, so reading the map
# there loses nothing it holds. Farther out, the retained views decide.
REMEMBERED_FLOOR = 0.25

BEARINGS = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
DIRECTIONS = np.column_stack((np.cos(BEARINGS), np.sin(BEARINGS)))
NORMALS = np.column_stack((-DIRECTIONS[:, 1], DIRECTIONS[:, 0]))
_DIRECTIONS_F32 = DIRECTIONS.astype(np.float32)
_NORMALS_F32 = NORMALS.astype(np.float32)
REVERSE_PROBE = np.column_stack((-np.linspace(0.02, 0.08, 4), np.zeros(4)))


def _pose_duplicate(
    positions: list[tuple[float, float, float]], accepted: list[int], index: int, distance_squared: float,
) -> bool:
    x, z, heading = positions[index]
    for other in accepted:
        ox, oz, oheading = positions[other]
        if (x - ox) ** 2 + (z - oz) ** 2 > distance_squared:
            continue
        yaw = abs(math.remainder(heading - oheading, math.tau))
        if yaw <= VIS_YAW_DEDUP:
            return True
    return False


def _trailing_candidates(
    positions: list[tuple[float, float, float]], dist2: list[float], accepted_set: set[int], redundant: float,
) -> list[int]:
    ox, oz, oheading = positions[0]
    ocos, osin = math.cos(oheading), math.sin(oheading)
    limit2 = (2 * VIS_POS_DEDUP) ** 2
    trailing = [
        i for i, (x, z, heading) in enumerate(positions)
        if i not in accepted_set and redundant < dist2[i] <= limit2
        and (x - ox) * ocos + (z - oz) * osin < -FOOTPRINT_BIN
        and abs(math.remainder(heading - oheading, math.tau)) <= math.pi / 2
    ]
    trailing.sort(key=lambda i: (dist2[i], i))
    return trailing


def _fill_octant_views(
    nearby: list[tuple[Pose, Scan]], positions: list[tuple[float, float, float]], dist2: list[float], *,
    selected: list[tuple[Pose, Scan]], accepted: list[int], accepted_set: set[int], cap: int,
) -> None:
    octant_width = math.tau / 8
    covered_octants = {int(((positions[i][2] + math.pi) % math.tau) / octant_width) % 8 for i in accepted}
    by_distance = sorted((i for i in range(len(nearby)) if i not in accepted_set), key=lambda i: (dist2[i], i))
    redundant = FOOTPRINT_BIN ** 2
    for index in by_distance:
        if len(selected) >= cap or len(covered_octants) == 8:
            break
        octant = int(((positions[index][2] + math.pi) % math.tau) / octant_width) % 8
        if octant not in covered_octants and not _pose_duplicate(positions, accepted, index, redundant):
            selected.append(nearby[index])
            accepted.append(index)
            accepted_set.add(index)
            covered_octants.add(octant)
    for index in by_distance:
        if len(selected) >= cap:
            break
        if index not in accepted_set and not _pose_duplicate(positions, accepted, index, VIS_POS_DEDUP ** 2):
            selected.append(nearby[index])
            accepted.append(index)
            accepted_set.add(index)


def _visible_scans(
    nearby: list[tuple[Pose, Scan]], *, radius: float, cap: int = MAX_VIS_VIEWS, keep_contacts: bool = True,
) -> list[tuple[Pose, Scan]]:
    """Keep a pose-diverse obstacle window, including the newest scan, contacts, and surround coverage."""
    _ = radius
    if not nearby:
        return []
    positions = [(point.x, point.z, point.heading) for point, _ in nearby]
    dist2 = [(x - positions[0][0]) ** 2 + (z - positions[0][1]) ** 2 for x, z, _ in positions]
    redundant = FOOTPRINT_BIN ** 2
    selected: list[tuple[Pose, Scan]] = []
    accepted: list[int] = []
    accepted_set: set[int] = set()

    def accept(index: int) -> None:
        selected.append(nearby[index])
        accepted.append(index)
        accepted_set.add(index)

    for index, item in enumerate(nearby):
        if index == 0 or (keep_contacts and bool(item[1].contacts)):
            accept(index)
    for index in _trailing_candidates(positions, dist2, accepted_set, redundant):
        if len(selected) >= cap or len(accepted) >= 4:
            break
        if not _pose_duplicate(positions, accepted, index, redundant):
            accept(index)
    _fill_octant_views(nearby, positions, dist2, selected=selected, accepted=accepted, accepted_set=accepted_set, cap=cap)
    if len(selected) <= cap:
        return selected
    forced = [item for index, item in enumerate(selected) if index == 0 or item[1].contacts]
    optional = [item for index, item in enumerate(selected) if index and not item[1].contacts]
    return forced[:cap] + optional[:cap - len(forced[:cap])]


def _world_pose(origin: Pose, scan: Scan) -> Pose:
    cached = getattr(scan, "_polar_pose", None)
    if cached is not None and cached[0] == origin:
        return cached[1]
    local = scan.pose
    cosine, sine = math.cos(origin.heading), math.sin(origin.heading)
    point = Pose(
        origin.x + local.x * cosine - local.z * sine,
        origin.z + local.x * sine + local.z * cosine,
        math.remainder(origin.heading + local.heading, math.tau),
    )
    object.__setattr__(scan, "_polar_pose", (origin, point))
    return point


def _footprint_cells(point: Pose, scan: Scan) -> np.ndarray | None:
    if not scan.footprint:
        return None
    token = (point.x, point.z, point.heading)
    cached = getattr(scan, "_polar_cells", None)
    if cached is not None and cached[0] == token:
        return cached[1]
    local = np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE
    cosine, sine = math.cos(point.heading), math.sin(point.heading)
    bias, span = 1 << 20, 1 << 21
    ix = np.rint((point.x + local[:, 0] * cosine - local[:, 1] * sine) / FOOTPRINT_BIN).astype(np.int64)
    iz = np.rint((point.z + local[:, 0] * sine + local[:, 1] * cosine) / FOOTPRINT_BIN).astype(np.int64)
    packed = (ix + bias) * span + (iz + bias)
    object.__setattr__(scan, "_polar_cells", (token, packed))
    return packed


def _binned_footprint(nearby: list[tuple[Pose, Scan]], pose: Pose | None, far: float, radius: float) -> np.ndarray:
    cells = [packed for point, scan in nearby if (packed := _footprint_cells(point, scan)) is not None]
    if not cells:
        return np.empty((0, 2))
    bias, span = 1 << 20, 1 << 21
    packed = np.unique(np.concatenate(cells))
    footprint = np.column_stack((packed // span - bias, packed % span - bias)) * FOOTPRINT_BIN
    if pose is not None and len(footprint):
        footprint = footprint[np.hypot(footprint[:, 0] - pose.x, footprint[:, 1] - pose.z) <= far + radius]
    return footprint


def _nearby_scans(
    pose: Pose | None, places: tuple[Keyframe, ...], far: float, current: Scan | None = None,
) -> list[tuple[Pose, Scan]]:
    limit = None if pose is None else 2 * far
    nearby = []
    for place in places:
        for scan in place.scans:
            point = _world_pose(place.pose, scan)
            if limit is not None and math.hypot(point.x - pose.x, point.z - pose.z) > limit:
                continue
            nearby.append((point, scan))
    if pose is not None and current is not None and current.rays and all(scan.tick != current.tick for _, scan in nearby):
        # The newest view is used even when too little has changed for it to be archived.
        nearby.append((pose, current))
    nearby.sort(key=lambda item: item[1].tick, reverse=True)
    return nearby


def _scan_window(
    pose: Pose | None, places: tuple[Keyframe, ...], far: float, radius: float, current: Scan | None = None,
) -> tuple[list[tuple[Pose, Scan]], list[tuple[Pose, Scan]], np.ndarray]:
    nearby = _nearby_scans(pose, places, far, current)
    visible = _visible_scans(nearby, radius=radius)
    tracks = _visible_scans([item for item in nearby if item[1].floor_rays], radius=radius, cap=MAX_FLOOR_TRACK_SCANS,
                            keep_contacts=False)
    return visible, tracks, _binned_footprint(nearby, pose, far, radius)


@dataclass(frozen=True, eq=False)
class _View:
    pose: Pose
    bounds: _FloorBounds
    near: np.ndarray
    angular_sigma: np.ndarray
    max_safe: float
    tracks: np.ndarray
    track_bearings: np.ndarray
    track_ranges: np.ndarray
    track_near: np.ndarray
    track_half_width: float
    height: float
    tick: int = -1
    reference: str = "place-0"

    def relative(self, points: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        offsets = (points - (self.pose.x, self.pose.z)) @ rotation(self.pose.heading)
        return np.arctan2(offsets[:, 1], offsets[:, 0]), np.hypot(offsets[:, 0], offsets[:, 1])

    def support(self, angle: np.ndarray, distance: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        bearings = self.bounds.bearings
        if len(bearings) == 1:
            columns = np.zeros(len(angle), dtype=int)
            inside = np.abs(angle - bearings[0]) <= 0.5 / SCALE
        else:
            columns = _nearest_column(angle, bearings)
            inside = np.ones(len(angle), dtype=bool)
        keep = inside & (distance >= self.near[columns])
        keep &= self.bounds.supported(angle, distance, distance + FLOOR_PAD)
        return keep, columns


def _view_bounds(
    scan: Scan, *, height: float, optics: Optics, far: float, scale: float,
) -> tuple[_FloorBounds, np.ndarray, np.ndarray]:
    """Reproject the conservative visibility limits of the stored departure rays."""
    p = project_scan(scan, height, optics, far=far)
    order = np.argsort(p.bearing)
    angle, safe = p.bearing[order], p.floor_limit(scale)[order]
    bounds = _FloorBounds(angle, safe, scan.floor_position_margin, scan.floor_heading_margin)
    near = _scan_near(angle, angle, optics, height, far=far, image_size=scan.image_size)
    return bounds, near, p.angular_sigma[order]


def _view(pose: Pose, scan: Scan, *, height: float, optics: Optics, far: float, scale: float) -> _View:
    bounds, near, angular_sigma = _view_bounds(scan, height=height, optics=optics, far=far, scale=scale)
    angle = bounds.bearings
    tracks = np.frombuffer(scan.floor_rays, dtype=FLOOR_RAY)
    track_bearings, track_elevation = ray_angles(tracks, scan.floor_optics, optics)
    distance = height / np.maximum(np.tan(track_elevation), 1e-6)
    tracked = (track_elevation > 0) & (distance <= far) & (tracks["odds"] < 0) & (tracks["weight"] > 0)
    retained = np.flatnonzero(tracked)
    retained = retained[np.argsort(track_bearings[retained])]
    track_bearings = track_bearings[retained]
    track_near = _scan_near(track_bearings, angle, optics, height, far=far, image_size=scan.image_size)
    half_width = (angle[-1] - angle[0]) / (2 * (len(angle) - 1)) if len(angle) > 1 else 0.5 / SCALE
    return _View(pose, bounds, near, angular_sigma, float(bounds.limits.max()), tracks[retained],
                 track_bearings, distance[retained], track_near, half_width, height, scan.tick, scan.reference)


_DISK_OFFSETS: dict[float, tuple[np.ndarray, np.ndarray]] = {}


def _disk_offsets(radius: float) -> tuple[np.ndarray, np.ndarray]:
    cached = _DISK_OFFSETS.get(radius)
    if cached is not None:
        return cached
    limit = radius / FOOTPRINT_BIN + math.sqrt(2) / 2 + 1e-9
    span = int(math.floor(limit))
    axis = np.arange(-span, span + 1, dtype=np.int32)
    ox, oz = np.meshgrid(axis, axis, indexing="ij")
    keep = np.hypot(ox, oz) <= limit
    cached = (np.ascontiguousarray(ox[keep], dtype=np.int32), np.ascontiguousarray(oz[keep], dtype=np.int32))
    _DISK_OFFSETS[radius] = cached
    return cached


def _occupancy_grid(footprint: np.ndarray, span: int) -> tuple[np.ndarray, int, int, int]:
    ix = np.rint(footprint[:, 0] / FOOTPRINT_BIN).astype(np.int32)
    iz = np.rint(footprint[:, 1] / FOOTPRINT_BIN).astype(np.int32)
    # Allow for both the query's distance outside the footprint and its neighbor offsets.
    padding = 2 * span + 2
    min_ix = int(ix.min()) - padding
    min_iz = int(iz.min()) - padding
    width = int(ix.max()) - min_ix + padding + 1
    height = int(iz.max()) - min_iz + padding + 1
    grid = np.zeros(width * height, dtype=np.bool_)
    grid[(ix - min_ix) * height + (iz - min_iz)] = True
    return grid, min_ix, min_iz, height


def _near_footprint(points: np.ndarray, grid: np.ndarray, origin: tuple[int, int, int], radius: float,
                    offsets: tuple[np.ndarray, np.ndarray]) -> np.ndarray:
    min_ix, min_iz, height = origin
    base = np.rint(points / FOOTPRINT_BIN).astype(np.int32)
    flat = (base[:, 0] - min_ix) * height + base[:, 1] - min_iz
    relative = points - base * FOOTPRINT_BIN
    covered = grid[flat] & (np.sum(relative * relative, axis=1) <= radius * radius)

    todo = np.flatnonzero(~covered)
    ox, oz = offsets
    i, j = np.nonzero(grid[flat[todo, None] + ox * height + oz])
    candidates = todo[i]
    dx = points[candidates, 0] - (base[candidates, 0] + ox[j]) * FOOTPRINT_BIN
    dz = points[candidates, 1] - (base[candidates, 1] + oz[j]) * FOOTPRINT_BIN
    covered[candidates[dx * dx + dz * dz <= radius * radius]] = True
    return covered


def _footprint_mask(points: np.ndarray, footprint: np.ndarray, radius: float) -> np.ndarray:
    """Mark samples within ``radius`` of a binned footprint cell."""
    covered = np.zeros(len(points), dtype=bool)
    if not len(footprint) or not len(points):
        return covered
    ox, oz = _disk_offsets(radius)
    span = int(max(abs(int(ox.min())), int(ox.max()), abs(int(oz.min())), int(oz.max())))
    grid, min_ix, min_iz, height = _occupancy_grid(footprint, span)
    lower = footprint.min(axis=0) - radius
    upper = footprint.max(axis=0) + radius
    inside = np.flatnonzero(np.all((points >= lower) & (points <= upper), axis=1))
    if len(inside):
        covered[inside] = _near_footprint(points[inside], grid, (min_ix, min_iz, height), radius, (ox, oz))
    return covered


def _body_offsets(points: np.ndarray, pose: Pose) -> tuple[np.ndarray, np.ndarray]:
    dx = points[:, 0] - pose.x
    dz = points[:, 1] - pose.z
    cosine, sine = math.cos(pose.heading), math.sin(pose.heading)
    return dx * cosine + dz * sine, -dx * sine + dz * cosine


def _floor_candidates(
    points: np.ndarray, indices: np.ndarray, pose: Pose, limit: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    forward, left = _body_offsets(points[indices], pose)
    distance2 = forward * forward + left * left
    in_range = (forward > 0) & (distance2 <= limit * limit)
    return indices[in_range], np.arctan2(left[in_range], forward[in_range]), np.sqrt(distance2[in_range])


def _track_evidence(view: _View, points: np.ndarray, todo: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    chosen, angles, distances = _floor_candidates(points, todo, view.pose, float(view.track_ranges.max()))
    bearings = view.track_bearings
    columns = _nearest_column(angles, bearings) if len(bearings) > 1 else np.zeros(len(angles), dtype=int)
    hit = np.abs(angles - bearings[columns]) <= view.track_half_width
    hit &= (distances >= view.track_near[columns]) & (distances + FLOOR_PAD <= view.track_ranges[columns])
    visible, _ = view.support(angles[hit], distances[hit])
    return chosen[hit][visible], view.tracks[columns[hit][visible]]


def _faces_bounds(pose: Pose, lower: np.ndarray, upper: np.ndarray) -> bool:
    cosine, sine = math.cos(pose.heading), math.sin(pose.heading)
    x = upper[0] if cosine >= 0 else lower[0]
    z = upper[1] if sine >= 0 else lower[1]
    return (x - pose.x) * cosine + (z - pose.z) * sine > 0


def _remembered_floor(mapped: MappedFloor, points: np.ndarray, pose: Pose) -> tuple[np.ndarray, np.ndarray]:
    """The map's floor and verified floor at points within ``REMEMBERED_FLOOR`` of the vehicle."""
    known, verified = mapped.at(points)
    near = np.hypot(points[:, 0] - pose.x, points[:, 1] - pose.z) <= REMEMBERED_FLOOR
    return known & near, verified & near


def _floor_mask(
    points: np.ndarray, footprint: np.ndarray, vis_views: list[_View], track_views: list[_View], radius: float, *,
    remembered: tuple[np.ndarray, np.ndarray],
) -> tuple[np.ndarray, np.ndarray]:
    """Start from the floor remembered near the vehicle, then add what the retained views and path show."""
    imaged, verified = remembered
    verified = verified | _footprint_mask(points, footprint, radius)
    imaged |= verified
    if not len(points):
        return verified, imaged
    lower, upper = points.min(axis=0), points.max(axis=0)
    for view in vis_views:
        if view.max_safe <= 0 or not _faces_bounds(view.pose, lower, upper):
            continue
        todo = np.flatnonzero(~imaged)
        if not todo.size:
            break
        chosen, angles, distances = _floor_candidates(points, todo, view.pose, view.max_safe)
        if chosen.size:
            supported, _ = view.support(angles, distances)
            imaged[chosen[supported]] = True

    odds = np.zeros(len(points), np.float32)
    weight = np.zeros(len(points), np.float32)
    for view in track_views:
        if not view.tracks.size or not _faces_bounds(view.pose, lower, upper):
            continue
        todo = np.flatnonzero(imaged & ~verified)
        if not todo.size:
            break
        indices, evidence = _track_evidence(view, points, todo)
        odds[indices] += evidence["odds"] / EVIDENCE_SCALE
        weight[indices] += evidence["weight"] / EVIDENCE_SCALE
        verified[indices] = (odds[indices] < B) & (weight[indices] > W_min)
    return verified, imaged


def _within(points: np.ndarray, indices: np.ndarray, pose: Pose, distance: float) -> np.ndarray:
    x = points[indices, 0] - pose.x
    z = points[indices, 1] - pose.z
    return indices[x * x + z * z <= distance * distance] if distance > 0 else indices[:0]


def polar_floor_mask(
    points_world: np.ndarray, places: tuple[Keyframe, ...], *, height: float | None, optics: Optics | None,
    far: float, radius: float, scale: float, mapped: MappedFloor, pose: Pose,
    margins: Margins | None = None,
) -> tuple[np.ndarray, np.ndarray]:
    """Evaluate the production floor predicate at arbitrary points in the place-0 frame."""
    visible, tracks, footprint = _scan_window(pose, places, far, radius)
    return _floor_mask(points_world, footprint, _views(visible, height, optics, far, scale, observer=pose, margins=margins),
                       _views(tracks, height, optics, far, scale, observer=pose, margins=margins), radius,
                       remembered=_remembered_floor(mapped, points_world, pose))


class Margins(NamedTuple):
    """Two-sigma translation and heading of a pose, and the place whose registration they are measured from."""

    position: float
    heading: float
    reference: str = "place-0"


def floor_margins(covariance: np.ndarray, reference: str = "place-0") -> Margins:
    """Two-sigma translation and heading of a pose covariance."""
    return Margins(2 * math.sqrt(max(0.0, float(np.linalg.eigvalsh(covariance[:2, :2])[-1]))),
                   2 * math.sqrt(max(0.0, float(covariance[2, 2]))), reference)


def _relative(view: _View, tick: int | None, margins: Margins | None) -> _View:
    """Give a stored view the pose uncertainty between its acquisition and the vehicle now.

    Odometry adds uncertainty to the last registration's place. A scan and the vehicle measured from the same place
    share everything up to their common point, so what separates them is the difference of their margins, in either
    direction. Measured from different places, their errors are independent: the scan keeps its own margins, the
    least the relative uncertainty can be. The live scan has none.
    """
    bounds = view.bounds
    if tick is not None and view.tick == tick:
        position = heading = 0.0
    elif margins is not None and margins.reference == view.reference:
        position = math.sqrt(abs(margins[0] ** 2 - bounds.position ** 2))
        heading = math.sqrt(abs(margins[1] ** 2 - bounds.heading ** 2))
    else:
        return view
    if position == bounds.position and heading == bounds.heading:
        return view
    return replace(view, bounds=_FloorBounds(bounds.bearings, bounds.limits, position, heading, bounds.minima))


def _views(
    selected: list[tuple[Pose, Scan]], height: float | None, optics: Optics | None, far: float, scale: float, *,
    observer: Pose | None = None, tick: int | None = None, margins: Margins | None = None,
) -> list[_View]:
    if height is None or optics is None:
        return []
    built = []
    for point, scan in selected:
        if not scan.rays:
            continue
        token = (point.x, point.z, point.heading, height, optics.epoch, far, scale)
        cached = getattr(scan, "_polar_view", None)
        if cached is not None and cached[0] == token:
            view = cached[1]
        else:
            view = _view(point, scan, height=height, optics=optics, far=far, scale=scale)
            object.__setattr__(scan, "_polar_view", (token, view))
        built.append(view if observer is None else _relative(view, tick, margins))
    return built


def _world_endpoints(point: Pose, scan: Scan, height: float, optics: Optics, far: float):
    token = (point.x, point.z, point.heading, height, optics.epoch, far)
    cached = getattr(scan, "_polar_world", None)
    if cached is not None and cached[0] == token:
        return cached[1]
    ends_token = (height, optics.epoch, far)
    cached_ends = getattr(scan, "_polar_ends", None)
    if cached_ends is not None and cached_ends[0] == ends_token:
        ends = cached_ends[1]
    else:
        ends = endpoints(scan, height, optics, far=far)
        object.__setattr__(scan, "_polar_ends", (ends_token, ends))
    raw = np.frombuffer(scan.rays, dtype=RAY)[ends.indices]
    keep = raw["kind"] != FLAT
    packed = (point.points(ends.points[keep]), ends.sigma[keep], raw[keep])
    object.__setattr__(scan, "_polar_world", (token, packed))
    return packed


def _endpoint_batch(
    selected: list[tuple[Pose, Scan]], pose: Pose, *, height: float | None, optics: Optics | None,
    far: float, radius: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    rows, uncertainty, raw_rows, scans = [], [], [], []
    if height is not None and optics is not None:
        for index, (point, scan) in enumerate(selected):
            if not scan.rays:
                continue
            world, sigma, raw = _world_endpoints(point, scan, height, optics, far)
            distance2 = np.square(world[:, 0] - pose.x) + np.square(world[:, 1] - pose.z)
            keep = np.flatnonzero(distance2 <= (far + radius)**2)
            if keep.size:
                rows.append(world[keep])
                uncertainty.append(sigma[keep])
                raw_rows.append(raw[keep])
                scans.append(np.full(keep.size, index, dtype=int))
    if not rows:
        return np.empty((0, 2)), np.empty(0), np.empty(0, dtype=RAY), np.empty(0, dtype=int)
    return np.concatenate(rows), np.concatenate(uncertainty), np.concatenate(raw_rows), np.concatenate(scans)


def _verified_hits(body: np.ndarray, sigma: np.ndarray, raw: np.ndarray, scans: np.ndarray,
                   *, far: float, scale: float) -> np.ndarray:
    verified = (raw["kind"] == VERIFIED) & (sigma <= MAX_VERIFIED_SIGMA)
    evidence = (raw["odds"] > 0) & (sigma <= MAX_VERIFIED_SIGMA)
    if not evidence.any():
        return verified
    angle = np.arctan2(body[:, 1], body[:, 0])
    columns = np.rint((angle + math.pi) * (ENVELOPE_BEARINGS / math.tau)).astype(int) % ENVELOPE_BEARINGS
    rings = math.ceil(far / POLAR_RADIAL_BIN)
    radial = (np.hypot(body[:, 0], body[:, 1]) / POLAR_RADIAL_BIN).astype(int)
    bins = columns * rings + np.minimum(radial, rings - 1)
    size = ENVELOPE_BEARINGS * rings
    scan_bins, inverse, count = np.unique(scans[evidence] * size + bins[evidence], return_inverse=True, return_counts=True)
    odds = raw["odds"][evidence] / EVIDENCE_SCALE
    weighted = odds * _localization_weight(sigma[evidence], scale, 2 * POLAR_RADIAL_BIN)
    per_scan = np.bincount(inverse, weights=weighted) / count
    total = np.bincount(scan_bins % size, weights=per_scan, minlength=size)
    return verified | ((total[bins] > A) & (sigma <= MAX_VERIFIED_SIGMA))


def _attenuate(
    points: np.ndarray, sigma: np.ndarray, views: list[_View], prior: np.ndarray, *, ratio: float = 0.75,
) -> np.ndarray:
    prior = prior.copy()
    for view in views:
        todo = np.flatnonzero(prior)
        if not todo.size:
            break
        chosen, angles, distances = _floor_candidates(points, todo, view.pose, view.max_safe)
        if not chosen.size:
            continue
        supported, columns = view.support(angles, distances)
        uncertainty = view.angular_sigma[columns] * (view.height ** 2 + distances ** 2) / view.height
        prior[chosen[supported & (uncertainty < ratio * sigma[chosen])]] = False
    return prior


def _contact_points(selected: list[tuple[Pose, Scan]], pose: Pose, far: float, radius: float,
                    obstacle_radius: float) -> np.ndarray:
    contacts = []
    for point, scan in selected:
        if scan.contacts:
            bearings = np.frombuffer(scan.contacts, dtype="<i2").reshape(-1, 2)[:, 0] / SCALE
            contacts.append(point.points(radius * np.column_stack((np.cos(bearings), np.sin(bearings)))))
    if not contacts:
        return np.empty((0, 2))
    world = np.concatenate(contacts)
    visible = _within(world, np.arange(len(world)), pose, far + obstacle_radius)
    return (world[visible] - (pose.x, pose.z)) @ rotation(pose.heading)


def _travel_batch(
    batch: np.ndarray, overlap: np.ndarray, radius: np.float32, radius2: np.float32,
) -> tuple[np.ndarray, np.ndarray]:
    along = batch @ _DIRECTIONS_F32.T
    across = batch @ _NORMALS_F32.T
    arc = np.sqrt(np.maximum(radius2 - across * across, np.float32(0.0)))
    hit = (np.abs(across) <= radius) & ((along > np.float32(1e-12)) | overlap[:, None])
    travel = np.where(hit, np.maximum(np.float32(0.0), along - arc), np.float32(np.inf))
    choice = np.argmin(travel, axis=0)
    return travel[choice, np.arange(ENVELOPE_BEARINGS)].astype(np.float64), choice


def _travel(points: np.ndarray, radius: float, far: float) -> tuple[np.ndarray, np.ndarray]:
    reach = np.full(ENVELOPE_BEARINGS, far)
    nearest = np.zeros(ENVELOPE_BEARINGS, dtype=int)
    if not len(points):
        return reach, nearest
    r32, r2_32 = np.float32(radius), np.float32(radius * radius)
    # A point already inside the body blocks every direction. Decide that in full precision: a point
    # placed on the body's edge must block only the half-plane facing it, and float32 rounding would
    # put some edge points inside.
    inside = np.einsum("ij,ij->i", points, points) < radius * radius - 1e-12
    for start in range(0, len(points), 1024):
        batch = np.asarray(points[start:start + 1024], dtype=np.float32)
        distance, choice = _travel_batch(batch, inside[start:start + 1024], r32, r2_32)
        closer = distance < reach
        reach[closer], nearest[closer] = distance[closer], start + choice[closer]
    return reach, nearest


def _wall_matches(angles: np.ndarray, candidate_angles: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Enumerate pairs within one bearing step, including the wrap at pi."""
    order = np.argsort(candidate_angles)
    sorted_angles = candidate_angles[order]
    periodic = np.concatenate((sorted_angles - math.tau, sorted_angles, sorted_angles + math.tau))
    width = math.tau / ENVELOPE_BEARINGS
    start = np.searchsorted(periodic, angles - width)
    count = np.searchsorted(periodic, angles + width, side="right") - start
    source = np.repeat(np.arange(len(angles)), count)
    offset = np.arange(len(source)) - np.repeat(np.cumsum(count) - count, count)
    return source, order[(start[source] + offset) % len(order)]


def _same_wall(prior: np.ndarray, verified: np.ndarray, sigma: np.ndarray, scale: float) -> np.ndarray:
    """Prefer verified or sharper endpoints behind a prior within its uncertainty band."""
    if not len(prior):
        return np.empty(0, dtype=bool)
    candidates = np.concatenate((prior, verified))
    angles = np.arctan2(candidates[:, 1], candidates[:, 0])
    ranges = np.hypot(candidates[:, 0], candidates[:, 1])
    source, alternative = _wall_matches(angles[:len(prior)], angles)
    candidate_sigma = np.concatenate((sigma, np.zeros(len(verified))))
    sharper = candidate_sigma[alternative] < 0.75 * sigma[source]
    delta = ranges[alternative] - ranges[source]
    same_surface = (ranges[source] > 1e-9) & (delta >= 0) & (delta <= 2 * scale * sigma[source])
    superseded = same_surface & ((alternative >= len(prior)) | sharper)
    keep = np.ones(len(prior), dtype=bool)
    keep[source[superseded]] = False
    return keep


def _rings(far: float) -> np.ndarray:
    parts = [np.arange(0.025, min(far, 0.10) + 1e-9, 0.025)]
    if far > 0.10 + 1e-9:
        parts.append(np.arange(0.15, min(far, 0.5) + 1e-9, 0.05))
    if far > 0.5 + 1e-9:
        parts.append(np.arange(0.60, far + 1e-9, 0.10))
    return np.concatenate(parts)


def _unknown_boundary(known: np.ndarray, rings: np.ndarray, radius: float) -> np.ndarray:
    adjacent = np.roll(known, 1, axis=0) | np.roll(known, -1, axis=0)
    adjacent[:, 1:] |= known[:, :-1]
    adjacent[:, :-1] |= known[:, 1:]
    outside = rings > radius
    first = outside & (np.cumsum(outside) == 1)
    return ~known & outside & (first | adjacent)


def _prior_limits(body: np.ndarray, sigma: np.ndarray, raw: np.ndarray, verified: np.ndarray, prior: np.ndarray, *,
                  scale: float, far: float, radius: float) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    survivors = _same_wall(body[prior], body[verified], sigma[prior], scale)
    reach, choice = _travel(body[prior][survivors], radius, far)
    if not survivors.any():
        return reach, np.full(ENVELOPE_BEARINGS, SIGMA), np.zeros(ENVELOPE_BEARINGS, dtype=bool)
    chosen_sigma = sigma[prior][survivors][choice]
    chosen_weight = raw["weight"][prior][survivors][choice]
    hit = reach < far
    return reach, np.where(hit, chosen_sigma, SIGMA), hit & (chosen_weight == 0)


class _ObstacleLimits(NamedTuple):
    verified: np.ndarray
    contact: np.ndarray
    prior: np.ndarray
    prior_sigma: np.ndarray
    prior_zero: np.ndarray
    verified_sigma: np.ndarray


def _verified_limits(body: np.ndarray, sigma: np.ndarray, radius: float, far: float) -> tuple[np.ndarray, np.ndarray]:
    reach, choice = _travel(body, radius, far)
    return reach, np.where(reach < far, sigma[choice], SIGMA) if len(sigma) else np.full(len(reach), SIGMA)


def _clean_verified(
    world: np.ndarray, body: np.ndarray, sigma: np.ndarray, raw: np.ndarray, scans: np.ndarray, *,
    views: list[_View], far: float, scale: float,
) -> tuple[np.ndarray, np.ndarray]:
    base_verified = _verified_hits(body, sigma, raw, scans, far=far, scale=scale)
    verified = base_verified
    coarse_verified = verified & (sigma * scale > 2 * POLAR_RADIAL_BIN)
    if coarse_verified.any():
        kept_coarse = _attenuate(world, sigma, views, coarse_verified, ratio=0.25)
        verified = (verified & ~coarse_verified) | kept_coarse
    return base_verified, verified


def _obstacle_clearance(
    pose: Pose, selected: list[tuple[Pose, Scan]], views: list[_View], *,
    height: float | None, optics: Optics | None, far: float, radius: float, scale: float,
) -> _ObstacleLimits:
    obstacle_radius = math.sqrt(2) * radius + OBSTACLE_PAD
    world, sigma, raw, scans = _endpoint_batch(selected, pose, height=height, optics=optics, far=far, radius=obstacle_radius)
    body = (world - (pose.x, pose.z)) @ rotation(pose.heading)
    base_verified, verified = _clean_verified(world, body, sigma, raw, scans, views=views, far=far, scale=scale)
    prior = _attenuate(world, sigma, views, ~base_verified & (raw["prior"] > 0))
    to_verified, verified_sigma = _verified_limits(body[verified], sigma[verified], obstacle_radius, far)
    to_contact = _travel(_contact_points(selected, pose, far, radius, obstacle_radius), obstacle_radius, far)[0]
    to_prior, prior_sigma, prior_zero = _prior_limits(
        body, sigma, raw, verified, prior, scale=scale, far=far, radius=obstacle_radius,
    )
    return _ObstacleLimits(to_verified, to_contact, to_prior, prior_sigma, prior_zero, verified_sigma)


@dataclass(frozen=True, eq=False)
class _PolarFloor:
    rings: np.ndarray
    unknown: np.ndarray
    unverified: np.ndarray
    reverse_known: bool
    known: np.ndarray


def _unknown_reach(known: np.ndarray, rings: np.ndarray, radius: float, far: float) -> np.ndarray:
    directions, radial = np.nonzero(_unknown_boundary(known, rings, radius))
    half_steps = 0.5 * np.diff(rings, prepend=0.0)
    barrier = DIRECTIONS[directions] * np.maximum(radius, rings[radial] - half_steps[radial])[:, None]
    return _travel(barrier, radius, far)[0]


def _polar_floor(
    pose: Pose, footprint: np.ndarray, vis_views: list[_View], track_views: list[_View], *, far: float, radius: float,
    mapped: MappedFloor,
) -> _PolarFloor:
    rings = _rings(far)
    samples = DIRECTIONS[:, None, :] * rings[None, :, None]
    world = pose.points(np.concatenate((samples.reshape(-1, 2), REVERSE_PROBE)))
    verified, imaged = _floor_mask(world, footprint, vis_views, track_views, radius,
                                   remembered=_remembered_floor(mapped, world, pose))
    known = imaged[:-len(REVERSE_PROBE)].reshape(samples.shape[:2])
    unverified = known & ~verified[:-len(REVERSE_PROBE)].reshape(known.shape)
    unknown = _unknown_reach(known, rings, radius, far)
    return _PolarFloor(rings, unknown, unverified, bool(imaged[-len(REVERSE_PROBE):].all()), known)


def _without_wall_moat(
    floor: _PolarFloor, limits: _ObstacleLimits, *,
    far: float, radius: float, scale: float,
) -> np.ndarray:
    verified, contact, prior, prior_sigma, _, verified_sigma = limits
    obstacle = np.minimum(np.minimum(verified, contact), prior)
    nearer_prior = (prior == obstacle) & (prior < np.minimum(verified, contact))
    nearer_verified = (verified == obstacle) & (verified < contact)
    obs_sigma = np.where(nearer_prior, prior_sigma, np.where(nearer_verified, verified_sigma, SIGMA))
    has_floor = np.any(floor.known & (floor.rings <= obstacle[:, None]), axis=1)
    obstacle_radius = math.sqrt(2) * radius + OBSTACLE_PAD
    # Bridge only the gap explained by the limiting obstacle and floor pad.
    slack = np.maximum(2 * scale * obs_sigma, 2 * FLOOR_PAD) + obstacle_radius
    moat = ((obstacle < far) & (floor.unknown < obstacle) & has_floor
            & (floor.unknown >= obstacle - slack))
    return np.where(moat, far, floor.unknown)


def _publish(
    limits: _ObstacleLimits,
    floor: _PolarFloor, unknown: np.ndarray, *, far: float,
) -> tuple[ClearanceEnvelope, np.ndarray, np.ndarray]:
    obstacle = np.minimum(np.minimum(limits.verified, limits.contact), limits.prior)
    tau = np.minimum(obstacle, unknown)
    contact_limit = (limits.contact == tau) & (tau < far)
    verified_limit = ((limits.verified == tau) & (tau < far)) | contact_limit
    unknown_limited = (unknown < obstacle) & (unknown < far)
    crosses_unverified = np.any(floor.unverified & (floor.rings <= tau[:, None]), axis=1)
    prior_only = ~verified_limit & ~unknown_limited & (limits.prior == tau) & (tau < far)
    prior_limited = ~verified_limit & ~unknown_limited & (prior_only | (crosses_unverified & (tau < far)))
    provenance = np.where(contact_limit, "contact_verified", np.where(
        verified_limit, "parallax_verified", np.where(prior_limited, "prior_only", "abstain"),
    ))
    sigma = np.where(contact_limit, SIGMA, np.where(verified_limit, np.maximum(SIGMA, limits.verified_sigma),
                                                   np.where(prior_only, limits.prior_sigma, SIGMA)))
    envelope = ClearanceEnvelope(
        bearings=tuple(map(float, BEARINGS)), tau=tuple(map(float, tau)),
        sigma=tuple(map(float, sigma)),
        provenance=tuple(provenance), thin_hazard=(False,) * ENVELOPE_BEARINGS,
        zero_parallax=tuple(map(bool, (prior_only & limits.prior_zero) | crosses_unverified)),
    )
    return envelope, obstacle, unknown_limited & (tau < SWEEP_GAP_TAU)


def _sweep_needs(obstacle: np.ndarray, gap: np.ndarray, *, reverse_known: bool, tick: int) -> tuple[EpistemicNeed, ...]:
    needs = []
    for bearing in (0.0, math.pi):
        sector = np.cos(BEARINGS - bearing) >= math.cos(SWEEP_SECTOR)
        can_reverse = bearing == 0.0 or reverse_known
        room = obstacle[sector].min() >= SWEEP_ROOM_TAU
        if (gap & sector).any() and room and can_reverse:
            needs.append(EpistemicNeed("parallax_at", "rotational_sweep", bearing, math.log(2.0), "moderate_speed", tick, 0.15))
    return tuple(needs)


def build_polar_envelope(
    pose: Pose, places: tuple[Keyframe, ...], *, height: float | None, optics: Optics | None,
    far: float, radius: float, scale: float, tick: int, mapped: MappedFloor, current: Scan | None = None,
    margins: Margins | None = None,
) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
    """Fuse local obstacles and floor support in the current counterclockwise body frame."""
    nearby = _nearby_scans(pose, places, far, current)
    visible = _visible_scans(nearby, radius=radius)
    tracks = _visible_scans([item for item in nearby if item[1].floor_rays], radius=radius,
                            cap=MAX_FLOOR_TRACK_SCANS, keep_contacts=False)
    footprint = _binned_footprint(nearby, pose, far, radius)
    vis_views = _views(visible, height, optics, far, scale, observer=pose, tick=tick, margins=margins)
    track_views = _views(tracks, height, optics, far, scale, observer=pose, tick=tick, margins=margins)
    limits = _obstacle_clearance(
        pose, visible, vis_views, height=height, optics=optics, far=far, radius=radius, scale=scale,
    )
    floor = _polar_floor(pose, footprint, vis_views, track_views, far=far, radius=radius, mapped=mapped)
    unknown = _without_wall_moat(floor, limits, far=far, radius=radius, scale=scale)
    envelope, obstacle, gap = _publish(limits, floor, unknown, far=far)
    return envelope, _sweep_needs(obstacle, gap, reverse_known=floor.reverse_known, tick=tick)
