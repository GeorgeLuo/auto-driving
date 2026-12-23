"""Compare H0 floor motion with H1 positive height after cancelling rotation."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .motion import ODOMETRY_TRANSLATION_DRIFT, Pose, TrackBearings, rotation

FLAT, PRIOR, VERIFIED = -1, 0, 1
BASELINE_SCALE = 0.02
TRACK_NOISE = 0.002
ASSOCIATION_ANGLE = np.deg2rad(2.5)
A, B, W_min = 4.6, -4.6, 2.0
MIN_HEIGHT_FRACTION = 0.2
ANCHOR_REFRESH_BASELINE = 2 * TRACK_NOISE / ODOMETRY_TRANSLATION_DRIFT
ANCHOR_REFRESH_TICKS = 12
MAX_ANCHORS = 512

TrackAnchor = tuple[int, int, float, float, float, float, float, float]


@dataclass(frozen=True, eq=False)
class BearingEvidence:
    """Carry the SPRT across image columns only when the candidate is matched again."""

    points: np.ndarray
    odds: np.ndarray
    weight: np.ndarray


@dataclass(frozen=True, eq=False)
class Samples:
    """Keep weighted log likelihood and observability separate for each ray."""

    odds: np.ndarray
    weight: np.ndarray
    elevated: np.ndarray | None = None


@dataclass(frozen=True, eq=False)
class Arbitration:
    """Keep decisions for inspection and only incremental likelihoods for fusion."""

    evidence: BearingEvidence
    labels: np.ndarray
    boundary: Samples
    floor: Samples
    anchors: tuple[TrackAnchor, ...] = ()


def arbitrate(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, stops: np.ndarray, *,
    pose: Pose, motion: Pose, height: float, tracks: TrackBearings | None,
    evidence: BearingEvidence | None, clearance_scale: float = 1.0,
    anchors: tuple[TrackAnchor, ...] = (), prev_pose: Pose | None = None, tick: int = 0,
) -> Arbitration:
    """Accumulate Λ for a matched departure without letting adjacent floor clear it."""
    indices = np.flatnonzero(stops)
    directions = np.column_stack((np.cos(bearings[indices]), np.sin(bearings[indices])))
    points = pose.points(directions * ranges[indices, None])
    odds, weight = np.zeros(len(bearings)), np.zeros(len(bearings))
    scales = sigma[indices] * clearance_scale
    floor = Samples(np.zeros(0), np.zeros(0))
    baseline = np.hypot(motion.x, motion.z)
    next_anchors: tuple[TrackAnchor, ...] = ()
    if tracks is not None and len(tracks.current):
        floor = Samples(np.zeros(len(tracks.current)), np.zeros(len(tracks.current)))
        if tracks.track_ids is not None and prev_pose is not None:
            odds[indices], weight[indices], floor, next_anchors = _track_evidence_multiframe(
                bearings, ranges[indices], scales, indices,
                height=height, pose=pose, prev_pose=prev_pose, motion=motion, tracks=tracks,
                anchors=anchors, tick=tick,
            )
        elif baseline > 0:
            odds[indices], weight[indices], floor = _track_evidence(
                bearings, ranges[indices], scales, indices, height=height, motion=motion, tracks=tracks,
            )
    Lambda, sum_w = odds[indices].copy(), weight[indices].copy()
    if len(points) and evidence is not None and len(evidence.points):
        distance = np.linalg.norm(points[:, None, :] - evidence.points, axis=2)
        nearest = distance.argmin(axis=1)
        same = ((distance[np.arange(len(points)), nearest] <= 0.025 + scales)
                & (distance.argmin(axis=0)[nearest] == np.arange(len(points))))
        Lambda[same] += evidence.odds[nearest[same]]
        sum_w[same] += evidence.weight[nearest[same]]
    Lambda = np.clip(Lambda, 2 * B, 2 * A)
    labels = np.full(len(bearings), PRIOR, dtype=np.int8)
    labels[indices[Lambda > A]] = VERIFIED
    labels[indices[(Lambda < B) & (sum_w > W_min)]] = FLAT
    return Arbitration(BearingEvidence(points, Lambda, sum_w), labels, Samples(odds, weight), floor, next_anchors)


def _unit(rays: np.ndarray) -> np.ndarray:
    return rays / np.maximum(np.linalg.norm(rays, axis=-1, keepdims=True), 1e-12)


@dataclass(frozen=True, eq=False)
class _Warp:
    """Evaluate the inverse floor-induced homography in level camera rays."""

    rays: np.ndarray
    translation: np.ndarray
    measured: np.ndarray
    depth: np.ndarray
    floor: np.ndarray
    elevated: np.ndarray


def _warp(height: float, motion: Pose, tracks: TrackBearings) -> _Warp:
    rays = tracks.current.copy()
    rays[:, :2] = rays[:, :2] @ rotation(motion.heading).T
    translation = np.array((motion.x, motion.z, 0.0))
    measured = _unit(tracks.previous)
    depth = height / np.maximum(-rays[:, 2], 1e-6)
    # Back-project to the floor then apply SE(2). In calibrated ray coordinates
    # this is H_π in the current-to-previous direction. Compare angular chord
    # residuals with an isotropic Gaussian, using a discrete minimum-height H1
    # component and the candidate depth, in place of a continuous height model.
    floor = _unit(rays * depth[:, None] + translation)
    elevated = _unit(rays * ((1 - MIN_HEIGHT_FRACTION) * depth[:, None]) + translation)
    return _Warp(rays, translation, measured, depth, floor, elevated)


def _warp_multiframe(
    height: float, dx: np.ndarray, dz: np.ndarray, dyaw: np.ndarray, *,
    current: np.ndarray, anchor_rays: np.ndarray,
) -> _Warp:
    c, s = np.cos(dyaw), np.sin(dyaw)
    rx, ry, rz = current[:, 0], current[:, 1], current[:, 2]
    rays = np.column_stack((c * rx - s * ry, s * rx + c * ry, rz))
    translation = np.column_stack((dx, dz, np.zeros_like(dx)))
    measured = _unit(anchor_rays)
    depth = height / np.maximum(-rays[:, 2], 1e-6)
    floor = _unit(rays * depth[:, None] + translation)
    elevated = _unit(rays * ((1 - MIN_HEIGHT_FRACTION) * depth[:, None]) + translation)
    return _Warp(rays, translation, measured, depth, floor, elevated)


def _resolve_anchors(
    tracks: TrackBearings, *, pose: Pose, prev_pose: Pose, motion: Pose,
    anchors: tuple[TrackAnchor, ...], tick: int,
) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, list[TrackAnchor]]:
    assert tracks.track_ids is not None
    anchor_map = {row[0]: row for row in anchors}
    count = len(tracks.current)
    dx, dz, dyaw = np.empty(count, dtype=np.float64), np.empty(count, dtype=np.float64), np.empty(count, dtype=np.float64)
    anchor_rays = np.empty((count, 3), dtype=np.float64)
    kept_meta: list[TrackAnchor] = []
    for i, tid_raw in enumerate(tracks.track_ids):
        tid = int(tid_raw)
        existing = anchor_map.get(tid)
        if existing is not None:
            rel = pose.relative_to(Pose(existing[2], existing[3], existing[4]))
            dx[i], dz[i], dyaw[i] = rel.x, rel.z, rel.heading
            anchor_rays[i] = existing[5:8]
            kept_meta.append(existing)
        else:
            dx[i], dz[i], dyaw[i] = motion.x, motion.z, motion.heading
            anchor_rays[i] = tracks.previous[i]
            kept_meta.append((tid, tick - 1, prev_pose.x, prev_pose.z, prev_pose.heading,
                              float(tracks.previous[i, 0]), float(tracks.previous[i, 1]), float(tracks.previous[i, 2])))
    return dx, dz, dyaw, anchor_rays, kept_meta


def _refresh_anchors(
    kept_meta: list[TrackAnchor], tracks: TrackBearings, *, pose: Pose,
    baseline: np.ndarray, floor_weight: np.ndarray, floor: Samples, tick: int,
) -> tuple[TrackAnchor, ...]:
    next_anchors: list[TrackAnchor] = []
    for i, meta in enumerate(kept_meta[:MAX_ANCHORS]):
        stale = baseline[i] >= ANCHOR_REFRESH_BASELINE or (tick - meta[1]) >= ANCHOR_REFRESH_TICKS
        observable = floor_weight[i] > 0 or (floor.elevated is not None and floor.elevated[i])
        if stale and observable:
            next_anchors.append((
                meta[0], tick, pose.x, pose.z, pose.heading,
                float(tracks.current[i, 0]), float(tracks.current[i, 1]), float(tracks.current[i, 2]),
            ))
        else:
            next_anchors.append(meta)
    return tuple(next_anchors)


def _track_evidence_multiframe(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, indices: np.ndarray, *,
    height: float, pose: Pose, prev_pose: Pose, motion: Pose, tracks: TrackBearings,
    anchors: tuple[TrackAnchor, ...], tick: int,
) -> tuple[np.ndarray, np.ndarray, Samples, tuple[TrackAnchor, ...]]:
    dx, dz, dyaw, anchor_rays, kept_meta = _resolve_anchors(
        tracks, pose=pose, prev_pose=prev_pose, motion=motion, anchors=anchors, tick=tick,
    )
    model = _warp_multiframe(height, dx, dz, dyaw, current=tracks.current, anchor_rays=anchor_rays)
    baseline = np.hypot(dx, dz)
    w = np.where(baseline > 0, np.clip(baseline / BASELINE_SCALE, 0, 1) * np.clip(tracks.texture, 0, 1), 0.0)
    error_floor = np.linalg.norm(model.floor - model.measured, axis=1)
    floor, floor_weight = _floor_samples(model, tracks, w, error_floor)
    boundary = _departure_samples(
        model, tracks, w, bearings=bearings, ranges=ranges, sigma=sigma, indices=indices,
        baseline=baseline, error_floor=error_floor, floor_weight=floor_weight,
    )
    next_anchors = _refresh_anchors(
        kept_meta, tracks, pose=pose, baseline=baseline, floor_weight=floor_weight, floor=floor, tick=tick,
    )
    return boundary.odds, boundary.weight, floor, next_anchors


def _track_evidence(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, indices: np.ndarray, *,
    height: float, motion: Pose, tracks: TrackBearings,
) -> tuple[np.ndarray, np.ndarray, Samples]:
    model = _warp(height, motion, tracks)
    baseline = np.hypot(motion.x, motion.z)
    w = np.clip(baseline / BASELINE_SCALE, 0, 1) * np.clip(tracks.texture, 0, 1)
    error_floor = np.linalg.norm(model.floor - model.measured, axis=1)
    floor, floor_weight = _floor_samples(model, tracks, w, error_floor)
    boundary = _departure_samples(
        model, tracks, w, bearings=bearings, ranges=ranges, sigma=sigma, indices=indices,
        baseline=baseline, error_floor=error_floor, floor_weight=floor_weight,
    )
    return boundary.odds, boundary.weight, floor


def _floor_samples(
    model: _Warp, tracks: TrackBearings, w: np.ndarray, error_floor: np.ndarray,
) -> tuple[Samples, np.ndarray]:
    """Keep only textured floor motion that differs from the positive-height prediction."""
    error_elevated = np.linalg.norm(model.elevated - model.measured, axis=1)
    floor_distinguishable = np.linalg.norm(model.elevated - model.floor, axis=1) >= TRACK_NOISE
    floor_llr = _llr(error_floor, error_elevated)
    floor_w = w * (floor_distinguishable & (tracks.current[:, 2] < 0) & (error_floor <= 2 * TRACK_NOISE))
    elevated = floor_distinguishable & (w > 0) & (floor_llr > 0) & (error_elevated <= 2 * TRACK_NOISE)
    return Samples(np.minimum(floor_llr, 0) * floor_w, floor_w * (floor_llr < 0), elevated), floor_w


def _departure_samples(
    model: _Warp, tracks: TrackBearings, w: np.ndarray, *, bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray,
    indices: np.ndarray, baseline: float | np.ndarray, error_floor: np.ndarray, floor_weight: np.ndarray,
) -> Samples:
    """Score the boundary along each bearing without treating a neighbouring floor point as a match."""
    trans = model.translation[None, :, :] if model.translation.ndim == 2 else model.translation
    structure = _unit(model.rays[None, :, :] * ranges[:, None, None] + trans)
    error_depth = np.linalg.norm(structure - model.measured, axis=2)
    high = ranges[:, None] <= (1 - MIN_HEIGHT_FRACTION) * model.depth
    alternative = np.where(high[:, :, None], structure, model.elevated)
    llr = _llr(error_floor, np.linalg.norm(alternative - model.measured, axis=2))
    distinguishable = np.linalg.norm(alternative - model.floor, axis=2) >= TRACK_NOISE
    angles = np.arctan2(tracks.current[:, 1], tracks.current[:, 0])
    offset = np.abs(bearings[:, None] - angles)
    # Positive structure can support nearby contour rays when depth agrees.
    # Negative evidence must hit the departure patch itself, even at jambs.
    base_arr = baseline[None, :] if isinstance(baseline, np.ndarray) else baseline
    tolerance = 3 * TRACK_NOISE + (sigma[:, None] / np.maximum(ranges[:, None], 0.025) ** 2) * base_arr
    positive = high & (error_depth <= tolerance) & (offset[indices] <= ASSOCIATION_ANGLE) & (llr > 0)
    on_departure = np.abs(model.depth - ranges[:, None]) <= np.minimum(0.025 + sigma[:, None], 0.05)
    negative = on_departure & (offset.argmin(axis=0) == indices[:, None]) & (floor_weight > 0) & (llr < 0)
    sample_w = distinguishable * (positive | negative) * w
    return Samples(np.sum(sample_w * llr, axis=1), np.sum(sample_w, axis=1))


def _llr(error_H0: np.ndarray, error_H1: np.ndarray) -> np.ndarray:
    """Limit one Gaussian residual pair's influence on the sequential test."""
    return np.clip((error_H0 ** 2 - error_H1 ** 2) / (2 * TRACK_NOISE ** 2), -2, 2)
