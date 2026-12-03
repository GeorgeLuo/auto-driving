"""Compare H0 floor motion with H1 positive height after cancelling rotation."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .motion import Pose, TrackBearings, rotation

FLAT, PRIOR, VERIFIED = -1, 0, 1
BASELINE_SCALE = 0.02
TRACK_NOISE = 0.002
ASSOCIATION_ANGLE = np.deg2rad(2.5)
A, B, W_min = 4.6, -4.6, 2.0
MIN_HEIGHT_FRACTION = 0.2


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


def arbitrate(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, stops: np.ndarray, *,
    pose: Pose, motion: Pose, height: float, tracks: TrackBearings | None,
    evidence: BearingEvidence | None, clearance_scale: float = 1.0,
) -> Arbitration:
    """Accumulate Λ for a matched departure without letting adjacent floor clear it."""
    indices = np.flatnonzero(stops)
    directions = np.column_stack((np.cos(bearings[indices]), np.sin(bearings[indices])))
    points = pose.points(directions * ranges[indices, None])
    odds, weight = np.zeros(len(bearings)), np.zeros(len(bearings))
    scales = sigma[indices] * clearance_scale
    floor = Samples(np.zeros(0), np.zeros(0))
    baseline = np.hypot(motion.x, motion.z)
    if tracks is not None and len(tracks.current):
        floor = Samples(np.zeros(len(tracks.current)), np.zeros(len(tracks.current)))
        if baseline > 0:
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
    return Arbitration(BearingEvidence(points, Lambda, sum_w), labels, Samples(odds, weight), floor)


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
    indices: np.ndarray, baseline: float, error_floor: np.ndarray, floor_weight: np.ndarray,
) -> Samples:
    """Score the boundary along each bearing without treating a neighbouring floor point as a match."""
    structure = _unit(model.rays[None, :, :] * ranges[:, None, None] + model.translation)
    error_depth = np.linalg.norm(structure - model.measured, axis=2)
    high = ranges[:, None] <= (1 - MIN_HEIGHT_FRACTION) * model.depth
    alternative = np.where(high[:, :, None], structure, model.elevated)
    llr = _llr(error_floor, np.linalg.norm(alternative - model.measured, axis=2))
    distinguishable = np.linalg.norm(alternative - model.floor, axis=2) >= TRACK_NOISE
    angles = np.arctan2(tracks.current[:, 1], tracks.current[:, 0])
    offset = np.abs(bearings[:, None] - angles)
    # Positive structure can support nearby contour rays when depth agrees.
    # Negative evidence must hit the departure patch itself, even at jambs.
    tolerance = 3 * TRACK_NOISE + sigma / np.maximum(ranges, 0.025) ** 2 * baseline
    positive = high & (error_depth <= tolerance[:, None]) & (offset[indices] <= ASSOCIATION_ANGLE) & (llr > 0)
    on_departure = np.abs(model.depth - ranges[:, None]) <= np.minimum(0.025 + sigma[:, None], 0.05)
    negative = on_departure & (offset.argmin(axis=0) == indices[:, None]) & (floor_weight > 0) & (llr < 0)
    sample_w = distinguishable * (positive | negative) * w
    return Samples(np.sum(sample_w * llr, axis=1), np.sum(sample_w, axis=1))


def _llr(error_H0: np.ndarray, error_H1: np.ndarray) -> np.ndarray:
    """Limit one Gaussian residual pair's influence on the sequential test."""
    return np.clip((error_H0 ** 2 - error_H1 ** 2) / (2 * TRACK_NOISE ** 2), -2, 2)
