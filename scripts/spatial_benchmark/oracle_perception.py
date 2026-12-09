"""Repeatable perception inputs for the benchmark's truth scene.

The camera is centred on the vehicle, at the map's height and pitch, with no
roll. A virtual 640 × 480 pinhole uses the map's vertical field of view, a
principal point at (319.5, 239.5), and square pixels. A one-parameter division
model approximates native barrel distortion, matching the native corner ray.
The oracle calibration publishes the same model.

The boundary prior samples 65 uniformly spaced body-relative bearings across
the rectified horizontal field by default. It uses the same conservative
5 cm occluder raster and half-cell ray steps as OracleCamera, with a range of
three action-seconds. Height does not affect this floor-level stop test. A ray
with no occluder reports the far limit while it stays on the floor grid. A ray
that leaves the floor rectangle stops on that sample, the map edge the vehicle
clamp refuses to cross.
Departure is rounded to the nearest virtual rectified row along the ray,
even if the base falls in the camera's blind band. Sigma is one central row.
Stop log-odds are ±8. A range jump of at least 0.25 action-seconds scores 0.95
on both neighbouring columns, with 0.05 elsewhere. The perspective field has
one sample per bearing along the rectified centre row. Up is the clockwise
angle from image up toward projected gravity-up, and latitude is positive
above the horizon. The previous calibrated focal length and pitch set the
rectified grid and the row quantization. Epoch zero denotes cold start.

The tracker samples 512 uniformly distributed floor points and 12 points per
vertical box face, using seed 3. Sight lines are clipped by the image and
tested against oriented boxes from the floor to their specified heights.
Only a hit strictly before the landmark hides it, so its own surface at the
endpoint is visible. The tracker models neither shading nor texture strength.
A 0.2 px Gaussian perturbation per coordinate is seeded by capture timestamp
and applied after visibility, so shared images retain the same measurements.
The structure-tensor minimum eigenvalue is a constant 1. Both providers use
the trial pose at the paused decision boundary and ignore the supplied pixels.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from implementations.decision_cycle.perception.feeds.camera import CameraFrame
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    ColumnPrior,
    FeatureTrack,
    FeatureTracks,
    Optics,
)
from scripts.spatial_benchmark.geometry import VIEW_RANGE, OracleCamera, floor_grid
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Box, Scene, Trajectory

WIDTH, HEIGHT = 640, 480
PRINCIPAL_POINT = ((WIDTH - 1) / 2, (HEIGHT - 1) / 2)
JAMB_JUMP_TAU = 0.25
MIN_EIGENVALUE = 1.0
TRACK_NOISE_PX = 0.2


def oracle_optics(scene: Scene) -> Optics:
    """Fit the division coefficient for p_distorted = p / (1 + k * |p|²)."""
    focal = (HEIGHT / 2) / math.tan(scene.vertical_fov / 2)
    # The native inverse sampler multiplies the distorted corner by 1 + 2b.
    native_corner_factor = 1.0 + 2.0 * scene.barrel_distortion
    corner_radius = math.hypot(WIDTH / 2, HEIGHT / 2) / focal * native_corner_factor
    distortion = (native_corner_factor - 1.0) / corner_radius ** 2
    return Optics(focal, distortion, scene.camera_pitch, 0.0, (0.0,) * 16, epoch=1)


class OracleColumnPrior:
    """Sample a perfect floor-departure prior along the rectified bearing grid."""

    def __init__(self, trajectory: Trajectory, *, columns: int = 65) -> None:
        if columns < 2:
            raise ValueError("the bearing grid needs at least two columns")
        scene = trajectory.scene
        self.trajectory = trajectory
        self.camera = OracleCamera.from_scene(scene, floor_grid(scene))
        self.optics = oracle_optics(scene)
        self.columns = columns

    def infer(self, _frame: CameraFrame, optics: Optics | None) -> BoundaryPrior:
        scene = self.trajectory.scene
        rectified = self.optics if optics is None else optics
        edge = math.atan(WIDTH / (2 * rectified.focal))
        bearings = np.linspace(-edge, edge, self.columns)
        ranges, hit = self.camera.boundary_ranges(self.trajectory.latest.pose, bearings, VIEW_RANGE * scene.full_speed)
        departure = np.arctan2(scene.camera_height, ranges)
        row = np.rint(rectified.focal * np.tan(departure - rectified.pitch))
        elevation = rectified.pitch + np.arctan(row / rectified.focal)
        sigma = math.atan(1 / self.optics.focal)
        jump = np.abs(np.diff(ranges)) >= JAMB_JUMP_TAU * scene.full_speed
        jamb = np.r_[jump, False] | np.r_[False, jump]
        columns = tuple(
            ColumnPrior(float(bearing), float(angle), sigma, 8.0 if stop else -8.0, 0.95 if edge else 0.05, False)
            for bearing, angle, stop, edge in zip(bearings, elevation, hit, jamb, strict=True)
        )
        up, latitude = self._perspective_field(bearings, rectified.pitch)
        return BoundaryPrior(columns, up, latitude, 0 if optics is None else optics.epoch)

    def _perspective_field(self, bearings: np.ndarray, rectified_pitch: float) -> tuple[tuple[float, ...], tuple[float, ...]]:
        """Measure projected plumb and ray elevation on the rectified central row."""
        u = -np.tan(bearings) * math.cos(rectified_pitch)
        up = np.arctan(u * math.tan(rectified_pitch))
        latitude = np.arcsin(-math.sin(rectified_pitch) / np.sqrt(1 + u ** 2))
        return tuple(map(float, up)), tuple(map(float, latitude))


@dataclass(frozen=True, eq=False)
class _ProjectedFrame:
    """Keep one set of noisy positions so a shared image has stable measurements."""

    captured_at_ms: int
    pixels: np.ndarray
    visible: np.ndarray


class OracleFeatureTracks:
    """Project stationary landmarks and pair the ones visible in both frames."""

    def __init__(
        self, trajectory: Trajectory, *, seed: int = 3, floor_landmarks: int = 512,
        face_landmarks: int = 12, noise_sigma: float = TRACK_NOISE_PX,
    ) -> None:
        self.trajectory = trajectory
        self.optics = oracle_optics(trajectory.scene)
        self.seed = seed
        self.noise_sigma = noise_sigma
        self.landmarks = _landmarks(trajectory.scene, np.random.default_rng(seed), floor_landmarks, face_landmarks)
        boxes = trajectory.scene.boxes
        self.centres = np.array([(box.x, box.height / 2, box.z) for box in boxes]).reshape(-1, 3)
        self.half_sizes = np.array([(box.width / 2, box.height / 2, box.depth / 2) for box in boxes]).reshape(-1, 3)
        self.cos = np.cos([box.rotation for box in boxes])
        self.sin = np.sin([box.rotation for box in boxes])

    def update(self, state: _ProjectedFrame | None, frame: CameraFrame) -> tuple[_ProjectedFrame, FeatureTracks | None]:
        current = self._project(self.trajectory.latest.pose, frame.captured_at_ms)
        if state is None:
            return current, None
        visible_ids = np.flatnonzero(state.visible & current.visible)
        tracks = tuple(
            FeatureTrack((float(u0), float(v0)), (float(u1), float(v1)), MIN_EIGENVALUE, track_id=int(idx))
            for idx, (u0, v0), (u1, v1) in zip(
                visible_ids, state.pixels[visible_ids], current.pixels[visible_ids], strict=True,
            )
        )
        return current, FeatureTracks(current.captured_at_ms, state.captured_at_ms, tracks, image_size=(WIDTH, HEIGHT))

    def _project(self, pose: SimPose, captured_at_ms: int) -> _ProjectedFrame:
        eye = np.array((pose.x, self.trajectory.scene.camera_height, pose.z))
        pixels, visible = _project_pixels(self.landmarks - eye, pose.heading, self.optics)
        visible[visible] = ~self._occluded(eye, self.landmarks[visible])
        rng = np.random.default_rng((self.seed, captured_at_ms))
        pixels += rng.normal(0.0, self.noise_sigma, pixels.shape)
        pixels.setflags(write=False)
        visible.setflags(write=False)
        return _ProjectedFrame(captured_at_ms, pixels, visible)

    def _local(self, points: np.ndarray) -> np.ndarray:
        dx, dy, dz = np.moveaxis(points[..., None, :] - self.centres, -1, 0)
        return np.stack((dx * self.cos - dz * self.sin, dy, dx * self.sin + dz * self.cos), axis=-1)

    def _occluded(self, eye: np.ndarray, points: np.ndarray) -> np.ndarray:
        """Intersect each sight segment with the three slabs of each box."""
        start = self._local(eye)
        step = self._local(points) - start
        moving = step != 0.0
        with np.errstate(divide="ignore", invalid="ignore"):
            lower = (-self.half_sizes - start) / step
            upper = (self.half_sizes - start) / step
        entry = np.where(moving, np.minimum(lower, upper), -np.inf).max(axis=-1)
        exit = np.where(moving, np.maximum(lower, upper), np.inf).min(axis=-1)
        parallel_miss = (~moving & (np.abs(start) > self.half_sizes)).any(axis=-1)
        return ((entry < 1.0 - 1e-8) & (exit >= np.maximum(entry, 0.0)) & ~parallel_miss).any(axis=-1)


def _project_pixels(offsets: np.ndarray, heading: float, optics: Optics) -> tuple[np.ndarray, np.ndarray]:
    """Project level-world offsets through camera pitch and the division lens."""
    dx, dy, dz = offsets.T
    forward = dx * math.cos(heading) + dz * math.sin(heading)
    right = -dx * math.sin(heading) + dz * math.cos(heading)
    cos, sin = math.cos(optics.pitch), math.sin(optics.pitch)
    depth = forward * cos - dy * sin
    down = -dy * cos - forward * sin
    in_front = depth > 0.0
    ideal = np.column_stack((right, down)) / np.where(in_front, depth, 1.0)[:, None]
    radial = optics.distortion * (ideal ** 2).sum(axis=1)
    pixels = ideal * (optics.focal / (1 + radial[:, None])) + PRINCIPAL_POINT
    # The physical branch ends at the division model's turning point. Rays
    # beyond it would fold back inside the image.
    visible = in_front & (radial <= 1) & ((pixels >= 0) & (pixels < (WIDTH, HEIGHT))).all(axis=1)
    return pixels, visible


def _landmarks(scene: Scene, rng: np.random.Generator, floor_count: int, face_count: int) -> np.ndarray:
    floor = np.zeros((floor_count, 3))
    floor[:, 0] = rng.uniform(-scene.columns / 2, scene.columns / 2, floor_count)
    floor[:, 2] = rng.uniform(-scene.rows / 2, scene.rows / 2, floor_count)
    return np.concatenate((floor, *(_face_landmarks(box, rng, face_count) for box in scene.boxes)))


def _face_landmarks(box: Box, rng: np.random.Generator, count: int) -> np.ndarray:
    """Sample all four vertical faces in local axes, then rotate into the scene."""
    x_span, z_span = box.width / 2, box.depth / 2
    tangent = rng.uniform(-1, 1, (4, count))
    x = x_span * np.concatenate((np.full(count, -1), np.full(count, 1), tangent[2], tangent[3]))
    z = z_span * np.concatenate((tangent[0], tangent[1], np.full(count, -1), np.full(count, 1)))
    y = rng.uniform(0, box.height, 4 * count)
    cos, sin = math.cos(box.rotation), math.sin(box.rotation)
    return np.column_stack((box.x + x * cos + z * sin, y, box.z - x * sin + z * cos))
