"""Camera bearings and actuator integration in the counterclockwise body frame."""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.shared.spatial_contract.values import Kinematics
from implementations.decision_cycle.perception.shared.spatial_understanding.values import FeatureTracks, Optics

ODOMETRY_TRANSLATION_FLOOR = 0.0005
ODOMETRY_TRANSLATION_DRIFT = 0.02
ODOMETRY_HEADING_FLOOR = 0.001
ODOMETRY_HEADING_DRIFT = 0.03


@dataclass(frozen=True)
class Pose:
    """Keep raw measurements relative to their acquisition pose when a Place moves."""

    x: float = 0.0
    z: float = 0.0
    heading: float = 0.0

    def points(self, local: np.ndarray) -> np.ndarray:
        return local @ rotation(self.heading).T + (self.x, self.z)

    def compose(self, local: Pose) -> Pose:
        x, z = self.points(np.array((local.x, local.z)))
        return Pose(float(x), float(z), math.remainder(self.heading + local.heading, math.tau))

    def relative_to(self, parent: Pose) -> Pose:
        xy = np.array((self.x - parent.x, self.z - parent.z)) @ rotation(parent.heading)
        return Pose(float(xy[0]), float(xy[1]), math.remainder(self.heading - parent.heading, math.tau))


def rotation(yaw: float) -> np.ndarray:
    cos, sin = math.cos(yaw), math.sin(yaw)
    return np.array(((cos, -sin), (sin, cos)))


@dataclass(frozen=True, eq=False)
class TrackBearings:
    """Hold level rays and the texture evidence used to weight their correspondence."""

    previous: np.ndarray  # forward, left, up, with unit horizontal norm
    current: np.ndarray
    texture: np.ndarray
    track_ids: np.ndarray | None = None


def level_rays(pixels: np.ndarray, image_size: tuple[float, float], optics: Optics) -> np.ndarray:
    distorted = (pixels - (np.asarray(image_size) - 1) / 2) / optics.focal
    # Invert r_d = r / (1 + k r²) on the physical branch, including k = 0.
    discriminant = 1 - 4 * optics.distortion * np.sum(distorted ** 2, axis=1)
    ideal = distorted * (2 / (1 + np.sqrt(np.maximum(discriminant, 0))))[:, None]
    right, down = ideal.T
    cos_roll, sin_roll = math.cos(optics.roll), math.sin(optics.roll)
    right, down = right * cos_roll - down * sin_roll, right * sin_roll + down * cos_roll
    cos_pitch, sin_pitch = math.cos(optics.pitch), math.sin(optics.pitch)
    rays = np.column_stack((cos_pitch - down * sin_pitch, -right, -sin_pitch - down * cos_pitch))
    rays /= np.maximum(np.linalg.norm(rays[:, :2], axis=1), 1e-12)[:, None]
    return rays


def bearings_from_tracks(tracks: FeatureTracks | None, optics: Optics) -> TrackBearings | None:
    if tracks is None or tracks.image_size is None or not tracks.tracks or optics.focal <= 0:
        return None
    a = level_rays(np.array([track.previous for track in tracks.tracks]), tracks.image_size, optics)
    b = level_rays(np.array([track.current for track in tracks.tracks]), tracks.image_size, optics)
    texture = np.array([track.min_eigenvalue for track in tracks.tracks])
    ids = np.array([track.track_id for track in tracks.tracks], dtype=np.int64) if all(
        track.track_id is not None for track in tracks.tracks
    ) else None
    return TrackBearings(a, b, texture, ids)


def _curvature(steering: float, kinematics: Kinematics) -> float:
    curve = kinematics.steering_curve
    if len(curve) >= 2:
        sample = (max(-1.0, min(1.0, steering)) + 1) * (len(curve) - 1) / 2
        low = min(int(sample), len(curve) - 2)
        return curve[low] + (sample - low) * (curve[low + 1] - curve[low])
    offset = steering - kinematics.trim
    return -offset * (kinematics.yaw_rate_left if offset <= 0 else kinematics.yaw_rate_right)


@dataclass(frozen=True)
class Odometry:
    """Retain the delayed write across decision boundaries, including discontinuities."""

    pose: Pose
    variance: tuple[float, float, float]
    path: tuple[Pose, ...]
    command: AutonomyControl | None
    pending: tuple[ControlApplication, ...]


def integrate(
    pose: Pose, start_ms: int, end_ms: int, kinematics: Kinematics, *,
    applications: tuple[ControlApplication, ...] | None, command: AutonomyControl | None,
    pending: tuple[ControlApplication, ...] = (), clamped: bool = False, frame_end_delivery: bool = False,
) -> Odometry:
    """Integrate signed arc length over held commands, dropping contact intervals."""
    if applications is None or end_ms < start_ms:
        return Odometry(pose, (0.015 ** 2, 0.015 ** 2, 0.06 ** 2), (), None, ())
    lag_ms = round(1000 * max(0.0, kinematics.lag))
    # A lockstep host can label a write with the end of its first motion sample.
    if frame_end_delivery:
        lag_ms = -lag_ms
    path: list[Pose] = [pose]
    travel = yaw = 0.0
    covered = True
    start = start_ms
    delayed = []
    for effective, item in _timed_writes(pending, applications, lag_ms):
        if effective > end_ms:
            delayed.append(item)
            continue
        if effective > start and not clamped:
            covered &= command is not None
            pose, distance, turn = _advance(path, pose, command, (effective - start) / 1000, kinematics)
            travel += abs(distance)
            yaw += abs(turn)
        start = max(start, effective)
        command = item.control
    if end_ms > start and not clamped:
        covered &= command is not None
        pose, distance, turn = _advance(path, pose, command, (end_ms - start) / 1000, kinematics)
        travel += abs(distance)
        yaw += abs(turn)
    if clamped or not covered:
        return Odometry(pose, (0.025 ** 2, 0.025 ** 2, 0.08 ** 2), (), command, tuple(delayed))
    slip = 1 - kinematics.slip_health
    translation = ODOMETRY_TRANSLATION_FLOOR + (ODOMETRY_TRANSLATION_DRIFT + slip) * travel
    angle = ODOMETRY_HEADING_FLOOR + (ODOMETRY_HEADING_DRIFT + slip) * yaw
    return Odometry(pose, (translation ** 2, translation ** 2, angle ** 2), tuple(path), command, tuple(delayed))


def _timed_writes(
    pending: tuple[ControlApplication, ...], applications: tuple[ControlApplication, ...], lag_ms: int,
) -> tuple[tuple[int, ControlApplication], ...]:
    writes = list(pending)
    for item in applications:
        if item not in writes:
            writes.append(item)
    ordered = sorted(writes, key=lambda write: write.delivered_at_ms or 0)
    return tuple((item.delivered_at_ms + lag_ms, item) for item in ordered if item.delivered_at_ms is not None)


def _advance(
    path: list[Pose], pose: Pose, command: AutonomyControl | None, seconds: float, kinematics: Kinematics,
) -> tuple[Pose, float, float]:
    if command is None or command.throttle == 0:
        return pose, 0.0, 0.0
    gain = kinematics.forward_gain if command.throttle > 0 else kinematics.reverse_gain
    distance = seconds * command.throttle * gain
    yaw = distance * _curvature(command.steering, kinematics)
    steps = max(1, math.ceil(abs(distance) / 0.01), math.ceil(abs(yaw) / 0.1))
    half_turn = yaw / (2 * steps)
    chord = distance / steps * float(np.sinc(half_turn / math.pi))
    step = Pose(chord * math.cos(half_turn), chord * math.sin(half_turn), 2 * half_turn)
    for _ in range(steps):
        pose = pose.compose(step)
        path.append(pose)
    return pose, distance, yaw


def relevel(rays: np.ndarray, source: Optics, target: Optics) -> np.ndarray:
    """Reinterpret an acquisition ray via its focal-centred distorted image coordinates."""
    forward, left, up = rays.T
    cp, sp = math.cos(source.pitch), math.sin(source.pitch)
    depth = forward * cp - up * sp
    down = -forward * sp - up * cp
    ideal = (np.column_stack((-left, down)) @ rotation(source.roll)) / depth[:, None]
    distorted = source.focal * ideal / (1 + source.distortion * np.sum(ideal ** 2, axis=1))[:, None]
    return level_rays(distorted, (1, 1), target)
