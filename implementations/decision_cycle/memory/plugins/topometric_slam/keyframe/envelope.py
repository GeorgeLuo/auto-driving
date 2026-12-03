"""Build the local clearance envelope directly from retained angular observations."""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, EpistemicNeed
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

from .motion import Pose, rotation
from .parallax import A, B, FLAT, VERIFIED, W_min
from .raster import (
    EVIDENCE_SCALE, FLOOR_RAY, MIN_PRIOR_ODDS, MISSING, RAY, SCALE,
    Keyframe, Scan, _FloorBounds, _intersect, _localization_weight, _nearest_column, _scan_near, endpoints, ray_angles,
)

ENVELOPE_BEARINGS = 72
SIGMA, MAX_VERIFIED_SIGMA = 0.01, 0.10
POLAR_RADIAL_BIN = 0.05
VIS_POS_DEDUP, VIS_YAW_DEDUP = 0.03, 0.04
SWEEP_GAP_TAU, SWEEP_ROOM_TAU, SWEEP_SECTOR = 0.12, 0.08, math.pi / 12
OBSTACLE_PAD = 0.025 * math.sqrt(0.5)
FLOOR_PAD = 0.0125

BEARINGS = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
DIRECTIONS = np.column_stack((np.cos(BEARINGS), np.sin(BEARINGS)))
NORMALS = np.column_stack((-DIRECTIONS[:, 1], DIRECTIONS[:, 0]))
REVERSE_PROBE = np.column_stack((-np.linspace(0.02, 0.08, 4), np.zeros(4)))


def _scan_window(
    pose: Pose | None, places: tuple[Keyframe, ...], far: float, radius: float,
) -> tuple[list[tuple[Pose, Scan]], np.ndarray]:
    nearby = [(place.pose.compose(scan.pose), scan) for place in places for scan in place.scans]
    nearby = [(point, scan) for point, scan in nearby
              if pose is None or math.hypot(point.x - pose.x, point.z - pose.z) <= 2 * far]
    nearby.sort(key=lambda item: item[1].tick, reverse=True)
    positions = np.array([(point.x, point.z, point.heading) for point, _ in nearby]).reshape(-1, 3)
    selected = []
    accepted = np.zeros(len(nearby), dtype=bool)
    for index, (point, scan) in enumerate(nearby):
        if not scan.contacts and not scan.floor_rays and index:
            difference = positions[:index] - positions[index]
            yaw = np.abs(np.remainder(difference[:, 2] + math.pi, math.tau) - math.pi)
            distance2 = np.square(difference[:, 0]) + np.square(difference[:, 1])
            nearby_position = distance2 <= VIS_POS_DEDUP**2
            similar_heading = yaw <= VIS_YAW_DEDUP
            if np.any(accepted[:index] & nearby_position & similar_heading):
                continue
        accepted[index] = True
        selected.append((point, scan))
    paths = [point.points(np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE)
             for point, scan in nearby if scan.footprint]
    footprint = np.unique(np.concatenate(paths), axis=0) if paths else np.empty((0, 2))
    if pose is not None:
        footprint = footprint[np.hypot(footprint[:, 0] - pose.x, footprint[:, 1] - pose.z) <= far + radius]
    return selected, footprint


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
    raw = np.frombuffer(scan.rays, dtype=RAY)
    angle, elevation = ray_angles(raw, scan.optics, optics)
    angular_sigma = raw["sigma"] / SCALE
    ranges, sigma, capped = _intersect(elevation, angular_sigma, raw["prior"], height=height, far=far)
    visible = (raw["kind"] != MISSING) & (elevation > 0)
    stops = visible & (raw["prior"] > 0) & ~capped
    safe = np.where(stops, ranges - 2 * scale * sigma, ranges)
    safe = np.where(visible & (np.abs(raw["prior"]) >= MIN_PRIOR_ODDS * EVIDENCE_SCALE), safe, 0)
    order = np.argsort(angle)
    angle, safe = angle[order], safe[order]
    bounds = _FloorBounds(angle, safe, scan.floor_position_margin, scan.floor_heading_margin)
    near = _scan_near(angle, angle, optics, height, far=far, image_size=scan.image_size)
    return bounds, near, angular_sigma[order]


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
                 track_bearings, distance[retained], track_near, half_width, height)


def _footprint_mask(points: np.ndarray, footprint: np.ndarray, radius: float) -> np.ndarray:
    covered = np.zeros(len(points), dtype=bool)
    # Chunk spatial comparisons to keep peak memory independent of path length.
    for centres in np.array_split(footprint, max(1, math.ceil(len(footprint) / 32))):
        if len(centres):
            todo = np.flatnonzero(~covered)
            x = points[todo, 0, None] - centres[:, 0]
            z = points[todo, 1, None] - centres[:, 1]
            covered[todo] = np.any(x * x + z * z <= radius**2, axis=1)
    return covered


def _floor_mask(
    points: np.ndarray, footprint: np.ndarray, views: list[_View], radius: float,
) -> tuple[np.ndarray, np.ndarray]:
    verified = _footprint_mask(points, footprint, radius)
    imaged = verified.copy()
    odds = np.zeros(len(points), np.float32)
    weight = np.zeros(len(points), np.float32)
    for view in views:
        todo = np.flatnonzero(~imaged)
        todo = _within(points, todo, view.pose, view.max_safe)
        angles, distances = view.relative(points[todo])
        supported, _ = view.support(angles, distances)
        imaged[todo[supported]] = True
        if not len(view.tracks):
            continue
        todo = _within(points, np.flatnonzero(~verified), view.pose, float(view.track_ranges.max()))
        angles, distances = view.relative(points[todo])
        bearings = view.track_bearings
        columns = (_nearest_column(angles, bearings) if len(bearings) > 1 else np.zeros(len(angles), dtype=int))
        hit = (np.abs(angles - bearings[columns]) <= view.track_half_width)
        hit &= (distances >= view.track_near[columns]) & (distances + FLOOR_PAD <= view.track_ranges[columns])
        visible, _ = view.support(angles[hit], distances[hit])
        indices = todo[hit][visible]
        tracks = view.tracks[columns[hit][visible]]
        odds[indices] += tracks["odds"] / EVIDENCE_SCALE
        weight[indices] += tracks["weight"] / EVIDENCE_SCALE
        verified[indices] = (odds[indices] < B) & (weight[indices] > W_min)
        imaged[indices] |= verified[indices]
    return verified, imaged


def _within(points: np.ndarray, indices: np.ndarray, pose: Pose, distance: float) -> np.ndarray:
    x = points[indices, 0] - pose.x
    z = points[indices, 1] - pose.z
    return indices[x * x + z * z <= distance * distance] if distance > 0 else indices[:0]


def polar_floor_mask(
    points_world: np.ndarray, places: tuple[Keyframe, ...], *, height: float | None, optics: Optics | None,
    far: float, radius: float, scale: float, pose: Pose | None = None,
) -> tuple[np.ndarray, np.ndarray]:
    """Evaluate the production floor predicate at arbitrary points in the place-0 frame."""
    selected, footprint = _scan_window(pose, places, far, radius)
    return _floor_mask(points_world, footprint, _views(selected, height, optics, far, scale), radius)


def _views(
    selected: list[tuple[Pose, Scan]], height: float | None, optics: Optics | None, far: float, scale: float,
) -> list[_View]:
    if height is None or optics is None:
        return []
    return [_view(point, scan, height=height, optics=optics, far=far, scale=scale) for point, scan in selected if scan.rays]


def _endpoint_batch(
    selected: list[tuple[Pose, Scan]], pose: Pose, *, height: float | None, optics: Optics | None,
    far: float, radius: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    rows, uncertainty, raw_rows, scans = [], [], [], []
    if height is not None and optics is not None:
        for index, (point, scan) in enumerate(selected):
            if not scan.rays:
                continue
            ends = endpoints(scan, height, optics, far=far)
            raw = np.frombuffer(scan.rays, dtype=RAY)[ends.indices]
            world = point.points(ends.points)
            keep = _within(world, np.flatnonzero(raw["kind"] != FLAT), pose, far + radius)
            rows.append(world[keep])
            uncertainty.append(ends.sigma[keep])
            raw_rows.append(raw[keep])
            scans.append(np.full(len(keep), index, dtype=int))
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


def _attenuate(points: np.ndarray, sigma: np.ndarray, views: list[_View], prior: np.ndarray) -> np.ndarray:
    prior = prior.copy()
    for view in views:
        todo = _within(points, np.flatnonzero(prior), view.pose, view.max_safe)
        if not len(todo):
            continue
        angles, distances = view.relative(points[todo])
        supported, columns = view.support(angles, distances)
        uncertainty = view.angular_sigma[columns] * (view.height**2 + distances**2) / view.height
        prior[todo[supported & (uncertainty < 0.75 * sigma[todo])]] = False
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


def _travel(points: np.ndarray, radius: float, far: float) -> tuple[np.ndarray, np.ndarray]:
    reach = np.full(ENVELOPE_BEARINGS, far)
    nearest = np.zeros(ENVELOPE_BEARINGS, dtype=int)
    for start in range(0, len(points), 1024):
        batch = points[start:start + 1024]
        along = batch @ DIRECTIONS.T
        across = batch @ NORMALS.T
        arc = np.sqrt(np.maximum(radius**2 - across**2, 0.0))
        hit = (np.abs(across) <= radius) & (along + arc >= 0)
        travel = np.where(hit, np.maximum(0.0, along - arc), np.inf)
        choice = np.argmin(travel, axis=0)
        distance = travel[choice, np.arange(ENVELOPE_BEARINGS)]
        closer = distance < reach
        reach[closer], nearest[closer] = distance[closer], start + choice[closer]
    return reach, nearest


def _rings(far: float) -> np.ndarray:
    return np.concatenate((np.arange(0.025, min(far, 0.5) + 1e-9, 0.025),
                           np.arange(0.55, far + 1e-9, POLAR_RADIAL_BIN)))


def _unknown_boundary(known: np.ndarray, rings: np.ndarray, radius: float) -> np.ndarray:
    adjacent = np.roll(known, 1, axis=0) | np.roll(known, -1, axis=0)
    adjacent[:, 1:] |= known[:, :-1]
    adjacent[:, :-1] |= known[:, 1:]
    outside = rings > radius
    first = outside & (np.cumsum(outside) == 1)
    return ~known & outside & (first | adjacent)


def _obstacle_clearance(
    pose: Pose, selected: list[tuple[Pose, Scan]], views: list[_View], *,
    height: float | None, optics: Optics | None, far: float, radius: float, scale: float,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    obstacle_radius = math.sqrt(2) * radius + OBSTACLE_PAD
    world, sigma, raw, scans = _endpoint_batch(selected, pose, height=height, optics=optics, far=far, radius=obstacle_radius)
    body = (world - (pose.x, pose.z)) @ rotation(pose.heading)
    verified = _verified_hits(body, sigma, raw, scans, far=far, scale=scale)
    prior = _attenuate(world, sigma, views, ~verified & (raw["prior"] > 0))
    to_verified, _ = _travel(body[verified], obstacle_radius, far)
    to_contact, _ = _travel(_contact_points(selected, pose, far, radius, obstacle_radius), obstacle_radius, far)
    to_prior, choice = _travel(body[prior], obstacle_radius, far)
    if prior.any():
        prior_sigma = np.where(to_prior < far, sigma[prior][choice], SIGMA)
        prior_zero = (to_prior < far) & (raw["weight"][prior][choice] == 0)
    else:
        prior_sigma = np.full(ENVELOPE_BEARINGS, SIGMA)
        prior_zero = np.zeros(ENVELOPE_BEARINGS, dtype=bool)
    return to_verified, to_contact, to_prior, prior_sigma, prior_zero


@dataclass(frozen=True, eq=False)
class _PolarFloor:
    rings: np.ndarray
    unknown: np.ndarray
    unverified: np.ndarray
    reverse_known: bool


def _polar_floor(pose: Pose, footprint: np.ndarray, views: list[_View], *, far: float, radius: float) -> _PolarFloor:
    rings = _rings(far)
    samples = DIRECTIONS[:, None, :] * rings[None, :, None]
    world = pose.points(np.concatenate((samples.reshape(-1, 2), REVERSE_PROBE)))
    verified, imaged = _floor_mask(world, footprint, views, radius)
    known = imaged[:-len(REVERSE_PROBE)].reshape(samples.shape[:2])
    unverified = known & ~verified[:-len(REVERSE_PROBE)].reshape(known.shape)
    boundary = _unknown_boundary(known, rings, radius)
    unknown, _ = _travel(samples[boundary], radius, far)
    return _PolarFloor(rings, unknown, unverified, bool(imaged[-len(REVERSE_PROBE):].all()))


def _without_wall_moat(
    floor: _PolarFloor, prior: np.ndarray, sigma: np.ndarray, *, far: float, radius: float, scale: float,
) -> np.ndarray:
    imaged_to_unknown = np.any(floor.unverified & (floor.rings <= floor.unknown[:, None]), axis=1)
    obstacle_radius = math.sqrt(2) * radius + OBSTACLE_PAD
    moat = ((prior < far) & (floor.unknown < prior) & imaged_to_unknown
            & (floor.unknown >= prior - 2 * scale * sigma - obstacle_radius))
    return np.where(moat, far, floor.unknown)


def _publish(
    limits: tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray],
    floor: _PolarFloor, unknown: np.ndarray, *, far: float,
) -> tuple[ClearanceEnvelope, np.ndarray, np.ndarray]:
    verified, contact, prior, prior_sigma, prior_zero = limits
    obstacle = np.minimum(np.minimum(verified, contact), prior)
    tau = np.minimum(obstacle, unknown)
    contact_limit = (contact == tau) & (tau < far)
    verified_limit = ((verified == tau) & (tau < far)) | contact_limit
    unknown_limited = (unknown < obstacle) & (unknown < far)
    crosses_unverified = np.any(floor.unverified & (floor.rings <= tau[:, None]), axis=1)
    prior_only = ~verified_limit & ~unknown_limited & (prior == tau) & (tau < far)
    prior_limited = ~verified_limit & ~unknown_limited & (prior_only | (crosses_unverified & (tau < far)))
    provenance = np.where(contact_limit, "contact_verified", np.where(
        verified_limit, "parallax_verified", np.where(prior_limited, "prior_only", "abstain"),
    ))
    envelope = ClearanceEnvelope(
        bearings=tuple(map(float, BEARINGS)), tau=tuple(map(float, tau)),
        sigma=tuple(map(float, np.where(prior_only, prior_sigma, SIGMA))),
        provenance=tuple(provenance), thin_hazard=(False,) * ENVELOPE_BEARINGS,
        zero_parallax=tuple(map(bool, (prior_only & prior_zero) | crosses_unverified)),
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
    far: float, radius: float, scale: float, tick: int,
) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
    """Fuse local obstacles and floor support in the current counterclockwise body frame."""
    selected, footprint = _scan_window(pose, places, far, radius)
    views = _views(selected, height, optics, far, scale)
    limits = _obstacle_clearance(pose, selected, views, height=height, optics=optics, far=far, radius=radius, scale=scale)
    floor = _polar_floor(pose, footprint, views, far=far, radius=radius)
    unknown = _without_wall_moat(floor, limits[2], limits[3], far=far, radius=radius, scale=scale)
    envelope, obstacle, gap = _publish(limits, floor, unknown, far=far)
    return envelope, _sweep_needs(obstacle, gap, reverse_known=floor.reverse_known, tick=tick)
