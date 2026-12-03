"""Estimate a topometric map using the declared perception and control inputs."""

from __future__ import annotations

import math
from dataclasses import dataclass, replace

import numpy as np

from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, ContactEvent, EpistemicNeed, OriginFix, PlaceGraph
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import (
    MapHistory, MapPipeline, MapPose, RayMap,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration, ClearanceScale, Contacts, SlamEstimate,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

from .envelope import build_polar_envelope
from .motion import Odometry, Pose, bearings_from_tracks, integrate, rotation
from .parallax import BearingEvidence, arbitrate
from .raster import (
    SCALE, Columns, Keyframe, Observations, Scan, contour, encode_columns, encode_floor, encode_path, floor_columns, project,
)
from .registration import Contour, register

VIEW_RANGE = 3.0
GRID_SIZE, GRID_RESOLUTION = 12.0, 0.025
CAPTURE_RADIUS = 1.0
MIN_KEYFRAME_TRAVEL, MIN_KEYFRAME_TURN, MIN_OVERLAP = 0.15, math.radians(25), 0.45
MAX_PLACES, HISTORY_RESERVE = 128, 64 * 1024


@dataclass(frozen=True, eq=False)
class TopometricState:
    """Keep odometry, raw-ray anchors and frontier history across provider calls."""

    timestamp_ms: int
    frame_index: int
    pose: Pose
    covariance: np.ndarray
    command: AutonomyControl | None
    pending: tuple[ControlApplication, ...]
    places: tuple[Keyframe, ...]
    current: str
    last_safe: str
    portals: tuple[tuple[str, str, int], ...]
    history: MapHistory
    evidence: BearingEvidence | None = None
    last_registration: int | None = None
    height: float | None = None
    optics: Optics | None = None
    prior_scale: float = 1.0


@dataclass(frozen=True, eq=False)
class _Localization:
    """Carry the registration quality and uncertainty together with its pose."""

    pose: Pose
    covariance: np.ndarray
    overlap: float


class KeyframeTopometricSlam:
    """Keep visual evidence and graph pose estimation behind the SLAM provider boundary.

    Local registration uses departure contours; persistent landmark matching,
    global loop closure and Place pose-graph optimization are deferred.
    """

    def __init__(self, *, footprint_radius: float, max_map_bytes: int = 512 * 1024,
                 frame_end_delivery: bool = False) -> None:
        if not math.isfinite(footprint_radius) or footprint_radius <= 0:
            raise ValueError("footprint_radius must be positive in action-seconds")
        if max_map_bytes < HISTORY_RESERVE + 4096:
            raise ValueError("max_map_bytes must leave room for the origin reference and frontier history")
        self.grid = g.FloorGrid(GRID_SIZE, GRID_SIZE, GRID_RESOLUTION)
        self.radius = footprint_radius
        self.max_map_bytes = max_map_bytes
        self.frame_end_delivery = frame_end_delivery

    def update(
        self, state: TopometricState | None, inputs: UnderstandingInputs, *,
        calibration: Calibration | None, contacts: Contacts, clearance: ClearanceScale | None,
    ) -> tuple[TopometricState, SlamEstimate]:
        if calibration is None:
            state = state or _initial_state(inputs)
            # The command interval cannot be integrated without calibrated kinematics.
            state = replace(state, timestamp_ms=inputs.timestamp_ms, frame_index=inputs.frame_index,
                            command=None, pending=(), evidence=None, height=None, optics=None)
            return state, SlamEstimate(PlaceGraph(), ClearanceEnvelope(), None, (), True)
        state, columns, scan, overlap = self._observe_tick(
            state, inputs, calibration=calibration, contacts=contacts, clearance=clearance,
        )
        fix, latest = self._origin_fix(state, scan, inputs.frame_index)
        state = replace(state, last_registration=latest)
        view = self._view(columns)
        mapper = MapPipeline(self.grid, MapPose(0, 0, 0), view=view, full_speed=1.0,
                             radius=self.radius, turn_radius=calibration.kinematics.turn_radius)
        observations = self._project(state)
        rays = RayMap(
            observations.free[:, ::-1], observations.verified[:, ::-1],
            observations.prior_sigma[:, ::-1], observations.footprint[:, ::-1],
            {place.place_id: _map_pose(place.pose, place.covariance) for place in state.places},
            {(a, b): count for a, b, count in state.portals}, state.current, state.last_safe,
            observations.zero_parallax[:, ::-1], observations.traversed_centres[:, ::-1],
            prior_free=observations.prior_free[:, ::-1], wall_moat=observations.wall_moat[:, ::-1],
        )
        history, mapped = mapper.update_rays(
            state.history, _map_pose(state.pose, _covariance(state.covariance)), inputs, rays, graph_only=True,
        )
        envelope, needs = self._envelope(state)
        return replace(state, history=history), SlamEstimate(
            mapped.graph, envelope, fix, needs, columns is None or overlap < MIN_OVERLAP,
        )

    def _envelope(self, state: TopometricState) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
        return build_polar_envelope(
            state.pose, state.places, height=state.height, optics=state.optics, far=VIEW_RANGE,
            radius=self.radius, scale=state.prior_scale, tick=state.frame_index,
        )

    def _observe_tick(
        self, state: TopometricState | None, inputs: UnderstandingInputs, *,
        calibration: Calibration, contacts: Contacts, clearance: ClearanceScale | None,
    ) -> tuple[TopometricState, Columns | None, Scan, float]:
        optics = calibration.optics
        initial = state is None
        state = state or _initial_state(inputs)
        height = calibration.camera_height_tau
        if height is not None and (not math.isfinite(height) or height <= 0):
            height = None
        known_contacts = tuple(event for event in contacts.events if event.status == "confirmed")
        clamped = any(event.tick >= state.frame_index and event.tick - event.duration <= inputs.frame_index
                      for event in known_contacts)
        odometry = integrate(
            state.pose, state.timestamp_ms, inputs.timestamp_ms, calibration.kinematics, applications=inputs.controls,
            command=state.command, pending=state.pending, clamped=clamped, frame_end_delivery=self.frame_end_delivery,
        )
        image_size = None if inputs.tracks is None else inputs.tracks.image_size
        acquisition_optics = _column_optics(inputs, state, optics)
        columns = None if acquisition_optics is None else floor_columns(
            inputs.boundary, acquisition_optics, far=VIEW_RANGE, height=height, image_size=image_size,
        )
        scan = Scan(Pose(), inputs.frame_index)
        if columns is not None:
            scan = replace(scan, rays=encode_columns(columns, np.zeros(len(columns.ranges), np.int8)),
                           epoch=columns.epoch, optics=acquisition_optics, image_size=image_size)

        anchor = next(place for place in state.places if place.place_id == state.current)
        localization = self._register(state, odometry, scan, anchor, height=height, optics=optics)
        pose = localization.pose
        evidence = None
        if columns is not None:
            evidence, scan = _arbitrate_scan(
                state, inputs, scan, columns, pose=pose, motion=odometry.pose.relative_to(state.pose),
                clearance=clearance, clamped=clamped, resolution=self.grid.resolution,
            )

        scan = _record_motion(scan, pose, odometry, known_contacts, certify_start=initial and not clamped)
        state = self._record(state, pose, localization.covariance, scan, localization.overlap)
        state = replace(state, pose=pose, covariance=localization.covariance, timestamp_ms=inputs.timestamp_ms,
                        frame_index=inputs.frame_index, command=odometry.command, pending=odometry.pending,
                        evidence=evidence, height=height, optics=optics,
                        prior_scale=1.0 if clearance is None else clearance.quantile)
        return state, columns, scan, localization.overlap

    @staticmethod
    def _view(columns: Columns | None) -> g.GridView:
        if columns is None:
            return g.GridView(math.pi / 2, VIEW_RANGE, VIEW_RANGE)
        return g.GridView(float(np.ptp(columns.bearings)), float(columns.near.min()), VIEW_RANGE)

    @staticmethod
    def _register(
        state: TopometricState, odometry: Odometry, scan: Scan, anchor: Keyframe, *, height: float | None, optics: Optics,
    ) -> _Localization:
        prediction, variance = odometry.pose, odometry.variance
        delta = prediction.relative_to(state.pose)
        heading = state.pose.heading
        dx, dz = rotation(heading) @ np.array((delta.x, delta.z))
        jacobian = np.array(((1, 0, -dz), (0, 1, dx), (0, 0, 1)))
        accumulated = jacobian @ state.covariance @ jacobian.T
        local = prediction.relative_to(anchor.pose)
        reference = _reference(anchor, Pose(), height, optics)
        if reference is None:
            return _Localization(prediction, accumulated + np.diag(variance), 0.0)
        fit = register(contour(scan, height, optics, far=VIEW_RANGE), reference, local, odometry_variance=variance)
        if not fit.valid:
            return _Localization(prediction, accumulated + np.diag(variance), fit.overlap)
        anchor_covariance = np.asarray(anchor.covariance).reshape(3, 3)
        rotate = np.eye(3)
        rotate[:2, :2] = rotation(anchor.pose.heading)
        return _Localization(anchor.pose.compose(fit.pose), anchor_covariance + rotate @ fit.covariance @ rotate.T,
                             fit.overlap)

    @staticmethod
    def _origin_fix(
        state: TopometricState, scan: Scan, tick: int,
    ) -> tuple[OriginFix, int | None]:
        pose, covariance, height = state.pose, state.covariance, state.height
        optics = state.optics
        if math.hypot(pose.x, pose.z) > CAPTURE_RADIUS:
            return OriginFix(pose.x, pose.z, pose.heading, _covariance(covariance), "graph", 0, True), state.last_registration
        origin = state.places[0]
        estimation = contour(scan, height, optics, far=VIEW_RANGE)
        # A newly collected scan cannot independently corroborate its own pose.
        reference = _reference(origin, pose, height, optics, before_tick=tick)
        fit = None if reference is None else register(estimation, reference, pose)
        if fit is not None and fit.valid:
            return OriginFix(fit.pose.x, fit.pose.z, fit.pose.heading, _covariance(fit.covariance),
                             "ray_registration", 0, True), tick
        age = tick if state.last_registration is None else tick - state.last_registration
        return OriginFix(pose.x, pose.z, pose.heading, _covariance(covariance), "graph",
                         max(1, age), True), state.last_registration

    def _record(
        self, state: TopometricState, pose: Pose, covariance: np.ndarray, scan: Scan, overlap: float,
    ) -> TopometricState:
        places = {place.place_id: place for place in state.places}
        current = places[state.current]
        links = {(a, b): count for a, b, count in state.portals}
        relative = pose.relative_to(current.pose)
        distance = math.hypot(relative.x, relative.z)
        crossed = _crossed_portal(state.pose, pose, current, places, links)
        limit = min(MAX_PLACES, (self.max_map_bytes - HISTORY_RESERVE) // 3600)
        moved = distance >= MIN_KEYFRAME_TRAVEL or abs(relative.heading) >= MIN_KEYFRAME_TURN
        if crossed is not None:
            _traversed(links, state.current, crossed)
            current = places[crossed]
        if (crossed is not None or (moved and overlap < MIN_OVERLAP)) and len(places) < limit:
            new = Keyframe(f"place-{len(places)}", pose, _covariance(covariance))
            _traversed(links, current.place_id, new.place_id)
            current = new

        scan = replace(
            scan, pose=pose.relative_to(current.pose),
            floor_position_margin=2 * math.sqrt(max(0.0, float(np.linalg.eigvalsh(covariance[:2, :2])[-1]))),
            floor_heading_margin=2 * math.sqrt(max(0.0, float(covariance[2, 2]))),
        )
        latest = current.scans[-1] if current.scans else None
        if _new_acquisition(scan, latest):
            current = replace(current, scans=(*current.scans, scan))
        places[current.place_id] = current
        last_safe = current.place_id if scan.footprint else state.last_safe
        return replace(state, places=self._bounded(tuple(places.values())), current=current.place_id,
                       last_safe=last_safe, portals=tuple((a, b, count) for (a, b), count in links.items()))

    def _bounded(self, places: tuple[Keyframe, ...]) -> tuple[Keyframe, ...]:
        """Protect each registration reference and thin old raw observations when full."""
        remaining = self.max_map_bytes - HISTORY_RESERVE - len(places) * 800
        used = sum(scan.cost for place in places for scan in place.scans)
        if used <= remaining:
            return places
        candidates = sorted((scan.tick, place.place_id, i, scan.cost)
                            for place in places for i, scan in enumerate(place.scans))
        remove: set[tuple[str, int]] = set()
        # Sample across older acquisitions first and keep the latest when possible.
        for start in (candidates[1::2], candidates[::2]):
            for _, name, index, cost in start:
                if used <= remaining:
                    break
                if index == 0:
                    continue
                remove.add((name, index))
                used -= cost
        return tuple(replace(place, scans=tuple(scan for i, scan in enumerate(place.scans)
                                                if (place.place_id, i) not in remove)) for place in places)

    def _project(self, state: TopometricState) -> Observations:
        return project(self.grid, state.places, height=state.height, optics=state.optics,
                       far=VIEW_RANGE, radius=self.radius, scale=state.prior_scale)

    def belief_raster(self, state: TopometricState) -> g.BeliefRaster:
        return self._belief_raster(self._project(state))

    def _belief_raster(self, observations: Observations) -> g.BeliefRaster:
        observed = np.full(self.grid.shape, g.UNKNOWN, np.int8)
        observed[observations.free | observations.footprint | observations.prior_free] = g.FREE
        observed[np.isfinite(observations.prior_sigma)] = g.PRIOR
        observed[observations.verified] = g.OCCUPIED
        return g.BeliefRaster(self.grid, observed)


def _initial_state(inputs: UnderstandingInputs) -> TopometricState:
    origin = Keyframe("place-0", Pose(), (0.0,) * 9)
    return TopometricState(inputs.timestamp_ms, inputs.frame_index, Pose(), np.zeros((3, 3)),
                           None, (), (origin,), origin.place_id, origin.place_id, (), MapHistory())


def _record_motion(
    scan: Scan, pose: Pose, odometry: Odometry, known_contacts: tuple[ContactEvent, ...], *, certify_start: bool,
) -> Scan:
    bearings = [(event.bearing, event.confidence) for event in known_contacts if event.bearing is not None]
    path = (pose,) if certify_start else odometry.path
    if path and pose != odometry.pose and not certify_start:
        path = tuple(pose.compose(point.relative_to(odometry.pose)) for point in path)
    return replace(scan, footprint=encode_path(path, pose),
                   contacts=np.rint(np.asarray(bearings) * SCALE).astype("<i2").tobytes())


def _arbitrate_scan(
    state: TopometricState, inputs: UnderstandingInputs, scan: Scan, columns: Columns, *,
    pose: Pose, motion: Pose, clearance: ClearanceScale | None, clamped: bool, resolution: float,
) -> tuple[BearingEvidence, Scan]:
    tracks = inputs.tracks
    rays = None
    if (tracks is not None and tracks.previous_captured_at_ms == state.timestamp_ms
            and tracks.captured_at_ms == inputs.timestamp_ms and not clamped):
        rays = bearings_from_tracks(tracks, scan.optics)
    scale = 1.0 if clearance is None else clearance.quantile
    # Only carry a bearing's sequential score while its acquisition geometry
    # is comparable. Stored raw rays are independently reprojected below.
    comparable = state.optics == scan.optics and state.height == columns.height
    result = arbitrate(
        columns.bearings, columns.ranges, columns.sigma, columns.stops, pose=pose, motion=motion,
        height=columns.height, tracks=rays, evidence=state.evidence if comparable else None,
        clearance_scale=scale,
    )
    floor = b"" if rays is None else encode_floor(columns, rays, result.floor, far=VIEW_RANGE, scale=scale, resolution=resolution)
    return result.evidence, replace(scan, rays=encode_columns(columns, result.labels, result.boundary),
                                    floor_rays=floor, floor_optics=scan.optics)


def _column_optics(inputs: UnderstandingInputs, state: TopometricState, optics: Optics) -> Optics | None:
    """Match the resampler epoch, using the first calibration for the cold-start epoch."""
    if inputs.boundary is None:
        return None
    epoch = inputs.boundary.optics_epoch
    if epoch == optics.epoch or (epoch == 0 and state.optics is None):
        return optics
    if state.optics is not None and epoch == state.optics.epoch:
        return state.optics
    return None


def _covariance(value: np.ndarray) -> tuple[float, ...]:
    return tuple(map(float, value.ravel()))


def _map_pose(pose: Pose, covariance: tuple[float, ...]) -> MapPose:
    # The shared mapper's grid uses clockwise-positive coordinates.
    return MapPose(pose.x, -pose.z, -pose.heading, covariance)


def _reference(
    place: Keyframe, pose: Pose, height: float | None, optics: Optics | None, *, before_tick: int | None = None,
) -> Contour | None:
    if height is None:
        return None
    scans = (scan for scan in place.scans if scan.rays and (before_tick is None or scan.tick < before_tick))
    # Prefer observations with overlapping frusta; avoid amplifying duplicate
    # points from a long series of nearly identical views.
    nearest = sorted(scans, key=lambda scan: math.hypot(scan.pose.x - pose.x, scan.pose.z - pose.z)
                     + 0.5 * abs(math.remainder(scan.pose.heading - pose.heading, math.tau)))
    for scan in nearest[:3]:
        rays = contour(scan, height, optics, far=VIEW_RANGE)
        if len(rays.points) >= 6 and rays.connected.sum() >= 2:
            return rays
    return None


def _new_acquisition(scan: Scan, latest: Scan | None) -> bool:
    if not (scan.rays or scan.footprint or scan.contacts):
        return False
    if latest is None or scan.contacts or scan.floor_rays or scan.epoch != latest.epoch:
        return True
    motion = scan.pose.relative_to(latest.pose)
    return (math.hypot(motion.x, motion.z) >= 0.008 or abs(motion.heading) >= 0.008
            or scan.rays != latest.rays or scan.floor_rays != latest.floor_rays or scan.floor_rays or (scan.footprint and not latest.footprint))


def _traversed(links: dict[tuple[str, str], int], a: str, b: str) -> None:
    pair = (a, b) if a < b else (b, a)
    links[pair] = links.get(pair, 0) + 1

def _crossed_portal(
    before: Pose, after: Pose, current: Keyframe, places: dict[str, Keyframe], links: dict[tuple[str, str], int],
) -> str | None:
    """Recognize reuse of an existing traversed edge by crossing its anchor bisector."""
    for a, b in links:
        if current.place_id not in (a, b):
            continue
        other = b if a == current.place_id else a
        target = places[other].pose
        old = math.hypot(before.x - target.x, before.z - target.z)
        new = math.hypot(after.x - target.x, after.z - target.z)
        previous = math.hypot(before.x - current.pose.x, before.z - current.pose.z)
        latest = math.hypot(after.x - current.pose.x, after.z - current.pose.z)
        if old >= previous and new < latest and new <= MIN_KEYFRAME_TRAVEL:
            return other
    return None
