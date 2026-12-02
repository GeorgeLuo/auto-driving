"""Test floor motion against depth-consistent structure over multiple views."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .motion import Pose, TrackBearings, rotation

FLAT, PRIOR, VERIFIED = -1, 0, 1
MIN_BASELINE = 0.02
MIN_TRACKS = 3
TRACK_NOISE = 0.002
ASSOCIATION_ANGLE = np.deg2rad(2.5)
SPRT_3D, SPRT_FLAT = 4.6, -4.6


@dataclass(frozen=True, eq=False)
class BearingEvidence:
    """Attach the sequential test to a boundary that can move across image columns."""

    points: np.ndarray
    score: np.ndarray
    support: np.ndarray


def arbitrate(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, stops: np.ndarray, *,
    pose: Pose, previous: Pose, height: float, tracks: TrackBearings | None,
    evidence: BearingEvidence | None, clearance_scale: float = 1.0,
) -> tuple[BearingEvidence, np.ndarray, np.ndarray]:
    """Use the inverse floor warp and a positive-height alternative near each candidate."""
    indices = np.flatnonzero(stops)
    directions = np.column_stack((np.cos(bearings[indices]), np.sin(bearings[indices])))
    points = pose.points(directions * ranges[indices, None])
    scores, support = np.zeros(len(points)), np.zeros(len(points), dtype=np.int32)
    if len(points) and evidence is not None and len(evidence.points):
        distance = np.linalg.norm(points[:, None, :] - evidence.points, axis=2)
        nearest = np.argmin(distance, axis=1)
        same = distance[np.arange(len(points)), nearest] <= (0.025 + sigma[indices] * clearance_scale)
        scores[same], support[same] = evidence.score[nearest[same]], evidence.support[nearest[same]]

    extended = ranges.copy()
    motion = pose.relative_to(previous)
    if tracks is not None and np.hypot(motion.x, motion.z) >= MIN_BASELINE and len(indices):
        llr, counts, observed_floor = _track_evidence(
            bearings, ranges[indices], sigma[indices] * clearance_scale, indices, height=height, motion=motion, tracks=tracks,
        )
        scores = np.clip(scores + llr, -2 * SPRT_3D, 2 * SPRT_3D)
        support = np.minimum(support + counts, 1000)
        extended[indices] = np.maximum(ranges[indices], observed_floor)

    labels = np.zeros(len(ranges), dtype=np.int8)
    labels[indices[(support >= MIN_TRACKS) & (scores >= SPRT_3D)]] = VERIFIED
    labels[indices[(support >= MIN_TRACKS) & (scores <= SPRT_FLAT)]] = FLAT
    return BearingEvidence(points, scores, support), labels, np.where(labels == FLAT, extended, ranges)


def _unit(rays: np.ndarray) -> np.ndarray:
    return rays / np.maximum(np.linalg.norm(rays, axis=-1, keepdims=True), 1e-12)


@dataclass(frozen=True, eq=False)
class _PlaneWarp:
    """Share the residuals under floor and structure hypotheses across the SPRT gates."""

    floor_depth: np.ndarray
    error_floor: np.ndarray
    error_3d: np.ndarray
    error_depth: np.ndarray
    high: np.ndarray
    distinguishable: np.ndarray


def _warp_models(ranges: np.ndarray, height: float, motion: Pose, tracks: TrackBearings) -> _PlaneWarp:
    rays = tracks.current.copy()
    rays[:, :2] = rays[:, :2] @ rotation(motion.heading).T
    translation = np.array((motion.x, motion.z, 0.0))
    measured = _unit(tracks.previous)
    floor_depth = height / np.maximum(-rays[:, 2], 1e-6)
    floor = _unit(rays * floor_depth[:, None] + translation)
    structure = _unit(rays[None, :, :] * ranges[:, None, None] + translation)
    elevated = _unit(rays * (0.8 * floor_depth)[:, None] + translation)
    # The closest credible alternative is at least one fifth of the camera height
    # above the floor. Stronger positive parallax uses the candidate's own range.
    high = ranges[:, None] <= 0.8 * floor_depth
    alternative = np.where(high[:, :, None], structure, elevated[None, :, :])
    return _PlaneWarp(
        floor_depth, np.linalg.norm(floor - measured, axis=1), np.linalg.norm(alternative - measured, axis=2),
        np.linalg.norm(structure - measured, axis=2), high, np.linalg.norm(alternative - floor, axis=2) >= TRACK_NOISE,
    )


def _track_evidence(
    bearings: np.ndarray, ranges: np.ndarray, sigma: np.ndarray, indices: np.ndarray, *,
    height: float, motion: Pose, tracks: TrackBearings,
) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    model = _warp_models(ranges, height, motion, tracks)
    eligible, likelihood = _test_hypotheses(model, ranges, sigma, motion)
    angles = np.arctan2(tracks.current[:, 1], tracks.current[:, 0])
    offset = np.abs(bearings[:, None] - angles)
    close = offset[indices] <= ASSOCIATION_ANGLE
    texture = np.clip(tracks.texture, 0.0, 1.0)
    eligible &= close & (texture > 0.05)
    likelihood *= texture
    # A floor track can extend only its own column. At a jamb, a track in an
    # adjacent opening cannot attest to clear floor behind a stop.
    same_column = offset.argmin(axis=0) == indices[:, None]
    beyond = (close & same_column & (model.error_floor < 2 * TRACK_NOISE)
              & (tracks.current[:, 2] < -1e-6) & (texture > 0.05))
    floor_extent = np.max(np.where(beyond, model.floor_depth, 0.0), axis=1)
    return np.sum(np.where(eligible, likelihood, 0.0), axis=1), eligible.sum(axis=1), floor_extent


def _test_hypotheses(
    model: _PlaneWarp, ranges: np.ndarray, sigma: np.ndarray, motion: Pose,
) -> tuple[np.ndarray, np.ndarray]:
    tolerance = 3 * TRACK_NOISE + sigma / np.maximum(ranges, 0.025) ** 2 * np.hypot(motion.x, motion.z)
    # Ground-speed texture must lie near the departure to clear it.
    floor_range = abs(model.floor_depth - ranges[:, None]) <= 0.025 + 2 * sigma[:, None]
    llr = (model.error_floor ** 2 - model.error_3d ** 2) / (2 * TRACK_NOISE ** 2)
    eligible = ((model.error_depth <= tolerance[:, None]) & (model.high | floor_range)
                & model.distinguishable & ((llr >= 0) | floor_range))
    return eligible, np.clip(llr, -2.0, 2.0)
