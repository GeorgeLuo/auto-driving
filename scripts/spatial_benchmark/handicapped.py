"""The truth SLAM provider with switchable monocular observability limits."""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from typing import Literal

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, OriginFix
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import SIGMA, MapHistory, RayMap
from implementations.decision_cycle.memory.shared.spatial_understanding.values import SlamEstimate
from implementations.decision_cycle.plan.plugins.risk_filter.plugin import RiskFilter
from scripts.spatial_benchmark.oracle import CAPTURE_RADIUS, OracleSlam, SlamState, _map_pose
from scripts.spatial_benchmark.oracle_perception import TRACK_NOISE_PX
from scripts.spatial_benchmark.truth import Trajectory, contact_point

Handicap = Literal["range", "parallax", "registration"]
ParallaxScope = Literal["ray", "braking"]
HANDICAPS: frozenset[Handicap] = frozenset({"range", "parallax", "registration"})

# Open experiment parameters. Use the hazard in the native floor-evidence test
# and one standard deviation of the difference of two independent image samples.
MIN_OBSTACLE_METRES = 0.03
PARALLAX_NOISE_MULTIPLIER = math.sqrt(2)
REGISTRATION_MIN_SAMPLES = 3  # SE(2) has three degrees of freedom


@dataclass(frozen=True)
class CameraPhysics:
    height: float  # action-seconds
    focal: float  # pixels
    row_sigma: float  # radians, the D1 departure uncertainty
    hazard_height: float  # action-seconds
    pixel_noise: float = TRACK_NOISE_PX

    def range_sigma(self, distance: np.ndarray) -> np.ndarray:
        return self.row_sigma * (self.height**2 + distance**2) / self.height

    def parallax_px(self, points: np.ndarray, heights: np.ndarray, first: np.ndarray, second: np.ndarray) -> np.ndarray:
        """Compare the two hypotheses at the second view after aligning them on the first ray."""
        vertical = heights - self.height
        alternative = np.where(heights == 0, self.hazard_height, 0.0) - self.height
        # Multiply both sight vectors by positive scale factors, avoiding a
        # division by depth for the limiting camera-height obstacle hypothesis.
        sign = np.where(vertical > 0, 1.0, -1.0)
        truth = np.column_stack((points - second, vertical))
        other = np.column_stack((alternative[:, None] * (points - first) +
                                 vertical[:, None] * (first - second), alternative * vertical))
        other *= sign[:, None]
        angle = np.arctan2(np.linalg.norm(np.cross(truth, other), axis=1), np.sum(truth * other, axis=1))
        # If the elevated observation is on the horizon, a floor point at
        # infinity is the limiting alternative. Obstacles above the camera
        # already exclude floor by elevation once a second view is available.
        return self.focal * np.where(vertical > 0, math.pi / 2, angle)


@dataclass(frozen=True, eq=False)
class _ImagingView:
    position: np.ndarray
    cells: np.ndarray  # packed visibility mask for the still-unverified cells


@dataclass(frozen=True, eq=False)
class _OriginView:
    tick: int
    samples: np.ndarray  # shared grid cell and exact box-face identity, packed into one integer


@dataclass(frozen=True, eq=False)
class HandicappedState:
    mapping: MapHistory
    next_footprint_frame: int
    observed: np.ndarray
    footprint_clear: np.ndarray
    wall_sigma: np.ndarray  # best view in action-seconds
    verified: np.ndarray
    views: tuple[_ImagingView, ...] = ()
    origin_views: tuple[_OriginView, ...] = ()
    last_registration: int | None = None
    contacts: tuple[tuple[float, float], ...] = ()


class HandicappedOracleSlam(OracleSlam):
    """Keep exact pose, visibility and breadcrumbs while limiting the published evidence."""

    def __init__(
        self, trajectory: Trajectory, *, handicaps: frozenset[Handicap] = HANDICAPS, zp_scope: ParallaxScope = "ray",
    ) -> None:
        super().__init__(trajectory)
        self.handicaps = handicaps
        self.zp_scope = zp_scope
        self.filter_horizon = RiskFilter().horizon_s
        self.speed = trajectory.scene.full_speed
        self.points = np.column_stack([axis.ravel() for axis in self.mapping.centres])
        self.face_count = max(1, 4 * len(trajectory.scene.boxes))

    def update(self, state, inputs, *, calibration, contacts, clearance):
        if not self.handicaps:
            return super().update(state, inputs, calibration=calibration, contacts=contacts, clearance=clearance)
        if calibration is None or calibration.optics is None or calibration.camera_height_tau is None:
            raise ValueError("handicapped SLAM requires oracle calibration")
        row_sigma = math.atan(1 / calibration.optics.focal)
        if inputs.boundary is not None and inputs.boundary.columns:
            row_sigma = inputs.boundary.columns[0].elevation_sigma  # oracle D1 uses one central row for every column
        physics = CameraPhysics(calibration.camera_height_tau, calibration.optics.focal,
                                row_sigma, MIN_OBSTACLE_METRES / self.speed)

        pose = self.trajectory.latest.pose
        floor, walls = self.camera.observe(pose, self.mapping.view.far)
        cursor = 1 if state is None else max(1, state.next_footprint_frame)
        state, reference = self._map(state, inputs, floor, walls, physics, calibration)
        state, fix = self._origin_fix(state, pose, walls, inputs.frame_index, physics)
        envelope = reference.envelope
        if "parallax" in self.handicaps:
            marks = state.contacts
            if contacts is not None and any(event.status == "confirmed" for event in contacts.events):
                marks = self._record_contacts(marks, cursor)
            state = replace(state, contacts=marks)
            envelope = self._contact_limits(envelope, marks)
        return state, SlamEstimate(reference.graph, envelope, fix, reference.needs, aperture_limited=False)

    def _map(self, state, inputs, floor, walls, physics, calibration):
        frames = self.trajectory.frames
        pose = _map_pose(frames[-1].pose)
        if state is None:
            state = HandicappedState(
                MapHistory(), 0, np.full(self.grid.shape, g.UNKNOWN, np.int8), np.zeros(self.grid.shape, bool),
                np.full(self.grid.shape, np.inf), np.zeros(self.grid.shape, bool),
            )
        footprint = state.footprint_clear | self.mapping.certified_footprint(
            _map_pose(frame.pose) for frame in frames[state.next_footprint_frame:] if not frame.contact
        )
        observed = state.observed.copy()
        observed[floor & (observed != g.OCCUPIED)] = g.FREE
        observed[walls] = g.OCCUPIED
        wall_sigma = self._wall_sigma(state.wall_sigma, walls, pose, physics)
        parallax = "parallax" in self.handicaps
        verified, views = (self._parallax(state, floor | walls, walls, pose, physics)
                           if parallax else (observed != g.UNKNOWN, ()))
        occupied = observed == g.OCCUPIED
        free = observed == g.FREE
        prior_wall = occupied & ~verified
        rays = RayMap(
            free & verified, occupied & verified, np.where(prior_wall, wall_sigma * self.speed, np.nan), footprint,
            None, {}, state.mapping.current, state.mapping.current, zero_parallax=prior_wall,
            prior_free=free & ~verified if parallax else None,
            verified_sigma=np.where(occupied & verified, wall_sigma * self.speed, np.nan) if "range" in self.handicaps else None,
        )
        history, mapped = self.mapping.update_rays(state.mapping, pose, inputs, rays)
        state = replace(state, mapping=history, next_footprint_frame=len(frames), observed=observed,
                        footprint_clear=footprint, wall_sigma=wall_sigma, verified=verified, views=views)
        if parallax and self.zp_scope == "braking":
            horizon = calibration.kinematics.lag + self.filter_horizon
            bits = self.braking_bits(state, mapped.envelope, horizon)
            mapped = replace(mapped, envelope=replace(mapped.envelope, zero_parallax=bits))
        return state, mapped

    def _wall_sigma(self, previous, walls, pose, physics):
        sigma = previous.copy()
        x, z = self.points[np.flatnonzero(walls)].T
        distance = np.hypot(x - pose.x, z - pose.z) / self.speed
        measured = physics.range_sigma(distance) if "range" in self.handicaps else SIGMA
        sigma[walls] = np.minimum(sigma[walls], measured)
        return sigma

    def _parallax(self, state, visible, walls, pose, physics):
        verified = state.verified.copy()
        unresolved = visible & ~verified
        candidates = np.flatnonzero(unresolved)
        position = np.array([pose.x, pose.z]) / self.speed
        if state.views and np.array_equal(state.views[-1].position, position):
            packed = np.packbits(unresolved, bitorder="little")
            if not np.any(packed & ~state.views[-1].cells):
                return verified, state.views
        threshold = PARALLAX_NOISE_MULTIPLIER * physics.pixel_noise
        for view in reversed(state.views):
            if not candidates.size:
                break
            if np.array_equal(view.position, position):
                continue  # yaw alone cannot distinguish hypotheses that share a ray
            shared = (view.cells[candidates // 8] >> (candidates % 8)) & 1
            indices = candidates[shared.astype(bool)]
            if not indices.size:
                continue
            points = self.points[indices] / self.speed
            heights = walls.ravel()[indices] * physics.hazard_height
            first = physics.parallax_px(points, heights, view.position, position)
            second = physics.parallax_px(points, heights, position, view.position)
            verified.ravel()[indices] = np.maximum(first, second) >= threshold
            candidates = candidates[~verified.ravel()[candidates]]
        # Monotone verification means a verified cell will never need another
        # pair. Every other observation remains eligible through the trial.
        if not candidates.size:
            return verified, state.views
        mask = unresolved & ~verified
        packed = np.packbits(mask, bitorder="little")
        view = _ImagingView(position, packed)
        if state.views and np.array_equal(state.views[-1].position, position):
            view = replace(view, cells=state.views[-1].cells | packed)
            return verified, (*state.views[:-1], view)
        return verified, (*state.views, view)

    def braking_bits(self, state: HandicappedState, envelope: ClearanceEnvelope, travel_tau: float) -> tuple[bool, ...]:
        """Narrow the ray flags to the provisional support used up to a given travel distance."""
        pose = _map_pose(self.trajectory.latest.pose)
        bearings = np.asarray(envelope.bearings)
        tau = np.asarray(envelope.tau) * self.speed
        horizon = self.speed * travel_tau
        floor = (state.observed == g.FREE) & ~(state.verified | state.footprint_clear)
        provisional = (state.observed == g.OCCUPIED) & ~state.verified
        prior = np.where(provisional, state.wall_sigma * self.speed, np.nan)
        wall, _, _ = self.mapping._prior_limits(pose, bearings, prior, provisional)
        wall_limits = (np.asarray(envelope.provenance) == "prior_only") & (wall <= tau + np.spacing(tau)) & (wall <= horizon)
        travel = np.minimum(tau, horizon)
        radius = self.mapping.radius + self.grid.resolution * math.sqrt(0.5)
        nearby = self.mapping._near(pose, float(travel.max(initial=0)) + radius) & ~self.mapping._near(pose, self.mapping.radius)
        directions, normals = self.mapping._directions(pose, bearings)
        distance = self.mapping._travel(np.argwhere(floor & nearby), pose, directions, normals, radius=radius)
        near_floor = (travel > 0) & (distance <= travel) & (distance < self.mapping.view.far)
        return tuple(map(bool, np.asarray(envelope.zero_parallax) & (wall_limits | near_floor)))

    def _origin_fix(self, state, pose, walls, tick, physics):
        x, z, heading = self.trajectory.relative(pose)
        in_capture = math.hypot(x, z) <= CAPTURE_RADIUS
        if "registration" not in self.handicaps:
            return state, OriginFix(x, z, heading, (0.0,) * 9, "ray_registration" if in_capture else "graph", 0, True)
        views, last = state.origin_views, state.last_registration
        registered = False
        if in_capture:
            samples = self._wall_samples(pose, walls)
            registered = samples.size > 0 and any(self._overlap(samples, view.samples, pose, physics)
                             for view in reversed(views) if view.tick < tick)
            if samples.size and (not views or not np.array_equal(views[-1].samples, samples)):
                views = (*views, _OriginView(tick, samples))
        if registered:
            last = tick
        age = tick if last is None else tick - last
        return replace(state, origin_views=views, last_registration=last), OriginFix(
            x, z, heading, (0.0,) * 9, "ray_registration" if registered else "graph", age, True,
        )

    def _wall_samples(self, pose, walls):
        """Give each visible wall cell the exact first intersected box face."""
        cells = np.flatnonzero(walls)
        if not cells.size:
            return cells
        origin = np.array([pose.x, pose.z])
        offsets = self.points[cells] - origin
        ranges = np.linalg.norm(offsets, axis=1)
        rays = offsets / np.maximum(ranges, np.finfo(float).eps)[:, None]
        first = np.full(cells.size, np.inf)
        faces = np.full(cells.size, -1)
        for index, box in enumerate(self.trajectory.scene.boxes):
            cos, sin = math.cos(box.rotation), math.sin(box.rotation)
            axes = np.array([[cos, -sin], [sin, cos]])
            local_origin = axes @ (origin - [box.x, box.z])
            direction = rays @ axes.T
            half = np.array([box.width / 2, box.depth / 2])
            moving = abs(direction) > np.finfo(float).eps
            safe = np.where(moving, direction, 1.0)
            a, b = (-half - local_origin) / safe, (half - local_origin) / safe
            entry = np.where(moving, np.minimum(a, b), -np.inf)
            exit = np.where(moving, np.maximum(a, b), np.inf).min(axis=1)
            axis = np.argmax(entry, axis=1)
            nearest = entry[np.arange(cells.size), axis]
            hit = ((nearest >= 0) & (nearest <= exit) & (nearest < first) &
                   (nearest <= self.mapping.view.far) & ~(~moving & (abs(local_origin) > half)).any(axis=1))
            first[hit] = nearest[hit]
            faces[hit] = 4 * index + 2 * axis[hit] + (direction[np.arange(cells.size), axis][hit] > 0)
        hit = faces >= 0
        return cells[hit] * self.face_count + faces[hit]

    def _overlap(self, samples, earlier, pose, physics):
        shared = np.intersect1d(samples, earlier, assume_unique=True)
        if shared.size < REGISTRATION_MIN_SAMPLES:
            return False
        points = (self.points[shared // self.face_count] - [pose.x, pose.z]) / self.speed
        bearings = np.arctan2(points[:, 1], points[:, 0]) - pose.heading
        bearings = (bearings + math.pi) % math.tau - math.pi
        if np.ptp(bearings) < math.atan(1 / physics.focal):
            return False
        faces = shared % self.face_count
        angles = np.array([-self.trajectory.scene.boxes[face // 4].rotation + (face % 4 // 2) * math.pi / 2
                           for face in faces])
        nx, nz = np.cos(angles), np.sin(angles)
        # Exact point-to-line Jacobian: one straight face, or parallel faces,
        # leave a translation direction unobservable.
        jacobian = np.column_stack((nx, nz, points[:, 0] * nz - points[:, 1] * nx))
        return bool(np.linalg.matrix_rank(jacobian) == 3)

    def _record_contacts(self, previous: tuple[tuple[float, float], ...], cursor: int) -> tuple[tuple[float, float], ...]:
        frames, scene = self.trajectory.frames, self.trajectory.scene
        fresh = (contact_point(scene, frames[i].pose)
                 for i in range(cursor, len(frames)) if frames[i].contact and not frames[i - 1].contact)
        return tuple(dict.fromkeys((*previous, *fresh)))

    def _contact_limits(self, envelope: ClearanceEnvelope, marks: tuple[tuple[float, float], ...]) -> ClearanceEnvelope:
        """Use confirmed contact points as hard obstacles for the swept disk."""
        if not marks:
            return envelope
        pose = self.trajectory.latest.pose
        bearings = np.asarray(envelope.bearings)
        angles = pose.heading - bearings
        directions = np.column_stack((np.cos(angles), np.sin(angles)))
        normals = np.column_stack((-directions[:, 1], directions[:, 0]))
        offsets = np.asarray(marks) - [pose.x, pose.z]
        along, across = offsets @ directions.T, offsets @ normals.T
        radicand = self.trajectory.scene.radius**2 - across**2
        reach = np.where((along > 0) & (radicand >= 0), along - np.sqrt(np.maximum(0, radicand)), np.inf)
        travel = np.maximum(0.0, reach.min(axis=0)) / self.speed
        limits = travel <= np.asarray(envelope.tau)
        return replace(
            envelope, tau=tuple(map(float, np.where(limits, travel, envelope.tau))),
            sigma=tuple(map(float, np.where(limits, SIGMA, envelope.sigma))),
            provenance=tuple(np.where(limits, "contact_verified", envelope.provenance)),
        )

    def belief_raster(self, state: HandicappedState | SlamState) -> g.BeliefRaster:
        if isinstance(state, SlamState):
            return super().belief_raster(state)
        observed = np.where((state.observed == g.OCCUPIED) & ~state.verified, g.PRIOR, state.observed)
        return self._local_raster(observed, state.footprint_clear)
