"""Robust point-to-line registration of bearing-ordered boundary contours."""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from .motion import Pose

MIN_INLIERS = 6
MATCH_DISTANCE = 0.12
MIN_INFORMATION = 100.0  # weakest-direction information of an independent fix: one sigma within 0.1
MAX_CONTOUR_GAP = 0.22
MIN_SIGMA = 0.008


@dataclass(frozen=True, eq=False)
class Contour:
    """Keep the visible contour breaks and the range uncertainty of their endpoints."""

    points: np.ndarray
    sigma: np.ndarray
    connected: np.ndarray  # whether the point connects to the next point


@dataclass(frozen=True, eq=False)
class Registration:
    """Report conditioning separately from overlap so a single wall cannot certify docking."""

    pose: Pose
    covariance: np.ndarray
    overlap: float
    valid: bool


def register(
    scan: Contour, target: Contour, seed: Pose, *, odometry_variance: tuple[float, float, float] | None = None,
    min_information: float = MIN_INFORMATION,
) -> Registration:
    """Fit a robust SE(2) correction, optionally with an odometry prior."""
    segments = _segments(target)
    if len(segments.starts) < 2 or len(scan.points) < MIN_INLIERS:
        return Registration(seed, np.zeros((3, 3)), 0.0, False)

    prior = np.zeros(3) if odometry_variance is None else 1 / np.asarray(odometry_variance)
    pose = seed
    for _ in range(6):
        linear = _linearize(scan, segments, pose)
        if linear.information is None:
            return Registration(seed, np.zeros((3, 3)), linear.overlap, False)
        information = linear.information
        error = np.array((pose.x - seed.x, pose.z - seed.z, math.remainder(pose.heading - seed.heading, math.tau)))
        update = -np.linalg.pinv(information + np.diag(prior), rcond=1e-4) @ (linear.gradient + prior * error)
        pose = Pose(pose.x + update[0], pose.z + update[1], math.remainder(pose.heading + update[2], math.tau))
        if np.linalg.norm(update) < 1e-4:
            break

    eigenvalues = np.linalg.eigvalsh(information)
    # The weakest observed direction must support a useful independent fix.
    correction = math.hypot(pose.x - seed.x, pose.z - seed.z)
    valid = eigenvalues[0] >= min_information and linear.overlap >= 0.45 and correction <= MATCH_DISTANCE
    covariance = np.linalg.pinv(information + np.diag(prior), rcond=1e-4)
    return Registration(pose, covariance, linear.overlap, bool(valid))


@dataclass(frozen=True, eq=False)
class _Segments:
    """Retain target geometry and its weights while the pose iterates."""

    starts: np.ndarray
    direction: np.ndarray
    length: np.ndarray
    normals: np.ndarray
    sigma: np.ndarray


def _segments(target: Contour) -> _Segments:
    delta = target.points[1:] - target.points[:-1]
    length = np.linalg.norm(delta, axis=1)
    good = target.connected & (length > 0.002) & (length < MAX_CONTOUR_GAP)
    starts = target.points[:-1][good]
    direction = delta[good] / length[good, None]
    normals = np.column_stack((-direction[:, 1], direction[:, 0]))
    target_sigma = np.maximum(target.sigma[:-1], target.sigma[1:])[good]
    return _Segments(starts, direction, length[good], normals, target_sigma)


@dataclass(frozen=True, eq=False)
class _Linearization:
    """Leave the information absent when geometric correspondences run out."""

    overlap: float
    information: np.ndarray | None = None
    gradient: np.ndarray | None = None


def _nearest(points: np.ndarray, segments: _Segments) -> tuple[np.ndarray, np.ndarray]:
    offsets = points[:, None, :] - segments.starts
    fraction = np.clip(np.sum(offsets * segments.direction, axis=2), 0, segments.length)
    distances = np.linalg.norm(offsets - fraction[:, :, None] * segments.direction, axis=2)
    nearest = np.argmin(distances, axis=1)
    return nearest, distances[np.arange(len(points)), nearest] < MATCH_DISTANCE


def _linearize(scan: Contour, segments: _Segments, pose: Pose) -> _Linearization:
    points = pose.points(scan.points)
    nearest, keep = _nearest(points, segments)
    overlap = float(np.mean(keep))
    if keep.sum() < MIN_INLIERS:
        return _Linearization(overlap)
    indices = nearest[keep]
    normal = segments.normals[indices]
    residual = np.sum((points[keep] - segments.starts[indices]) * normal, axis=1)
    scale = np.hypot(scan.sigma[keep], segments.sigma[indices]).clip(MIN_SIGMA)
    inliers = np.abs(residual) <= 3 * scale
    if inliers.sum() < MIN_INLIERS:
        return _Linearization(overlap)
    relative = points[keep] - (pose.x, pose.z)
    jacobian = np.column_stack((normal, -relative[:, 1] * normal[:, 0] + relative[:, 0] * normal[:, 1]))
    robust = np.minimum(1, 1.5 * scale / np.maximum(np.abs(residual), 1e-12))
    weighted = jacobian * (robust / scale ** 2 * inliers)[:, None]
    return _Linearization(overlap, jacobian.T @ weighted, weighted.T @ residual)
