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
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import GAIN_RANGE
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import (
    PLACE_SPACING, MapHistory, MapPipeline, MapPose, RayMap,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration, ClearanceScale, Contacts, SlamEstimate,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics

from .envelope import build_polar_envelope, floor_margins
from .motion import Odometry, Pose, bearings_from_tracks, integrate, rotation
from .parallax import BearingEvidence, TrackAnchor, arbitrate
from .raster import (
    MAX_PATH_POINTS, SCALE, Columns, FusionCache, Keyframe, MappedFloor, Observations, Scan, contour, encode_columns,
    encode_floor, encode_path, floor_columns, project_incremental,
)
from .registration import Contour, register

VIEW_RANGE = 3.0
GRID_SIZE, GRID_RESOLUTION = 12.0, 0.025
CAPTURE_RADIUS = 1.0
# A fresh origin fix stops the vehicle once it reads inside the dock box (MissionConfig.dock_position, dock_heading).
# Two sigma of the fit's weakest direction must keep that stop inside the slack return (evaluation.SLACK): in tau and
# in radians, 2 / sqrt(information) <= return - box. Position binds: (2 / (0.68 - 0.15)) ** 2 = 14.2.
# The general gate (registration.MIN_INFORMATION) is the strict return's: 2 / sqrt(100) + 0.15 = 0.35 ~ 0.34.
DOCK_BOX, SLACK_RETURN = (0.15, 0.35), (0.68, 1.0)
ORIGIN_MIN_INFORMATION = max((2 / (limit - box)) ** 2 for limit, box in zip(SLACK_RETURN, DOCK_BOX))
ORIGIN_FIX_CARRY = 2  # decisions odometry carries an origin registration: the planner's FIX_MAX_AGE
MIN_KEYFRAME_TRAVEL, MIN_KEYFRAME_TURN, MIN_OVERLAP = 0.15, math.radians(25), 0.45
# Motion that archives another scan or invalidates the cached place graph.
ACQUIRE_TRAVEL = MIN_KEYFRAME_TRAVEL / 2
ACQUIRE_TURN = MIN_KEYFRAME_TURN / 3
PATH_BIN = GRID_RESOLUTION / 5
MAX_PLACES, HISTORY_RESERVE = 128, 64 * 1024
BOUNDED_FILL = 0.8  # thin to this share of the budget, so the next scans do not trigger thinning again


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
    origin_registration: tuple[Pose, OriginFix] | None = None  # graph pose and fix of the last origin registration
    height: float | None = None
    optics: Optics | None = None
    prior_scale: float = 1.0
    fusion: FusionCache | None = None
    track_anchors: tuple[TrackAnchor, ...] = ()
    graph_cache: tuple[PlaceGraph, Pose, int, str, str, object, int, int, float | None, Optics | None, float] | None = None
    planning_fusion: FusionCache | None = None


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
        fix, latest, registration = self._origin_fix(state, scan, inputs.frame_index)
        state = replace(state, last_registration=latest, origin_registration=registration)
        reuse_graph = self._reusable_graph(state, inputs)
        if reuse_graph is not None:
            graph = reuse_graph
        else:
            state, graph = self._build_graph(state, inputs, columns, calibration)
        envelope, needs = self._envelope(state, scan)
        envelope_pose = OriginFix(
            state.pose.x, state.pose.z, state.pose.heading, _covariance(state.covariance), "graph", 0, True,
        )
        return state, SlamEstimate(
            graph, envelope, fix, needs, columns is None or overlap < MIN_OVERLAP,
            envelope_pose=envelope_pose,
        )

    def _build_graph(
        self, state: TopometricState, inputs: UnderstandingInputs, columns: Columns | None, calibration: Calibration,
    ) -> tuple[TopometricState, PlaceGraph]:
        _, fusion = self._fuse(state)
        observations, planning_fusion = self._fuse_planning(state)
        mapper = MapPipeline(self.grid, MapPose(0, 0, 0), view=self._view(columns), full_speed=1.0,
                             radius=self.radius, turn_radius=calibration.kinematics.turn_radius)
        rays = RayMap(
            observations.free[:, ::-1], observations.verified[:, ::-1],
            observations.prior_sigma[:, ::-1], observations.footprint[:, ::-1],
            {place.place_id: _map_pose(place.pose, place.covariance) for place in state.places},
            {(a, b): count for a, b, count in state.portals}, state.current, state.last_safe,
            observations.zero_parallax[:, ::-1], observations.traversed_centres[:, ::-1],
            prior_free=observations.prior_free[:, ::-1], wall_moat=observations.wall_moat[:, ::-1],
            ray_stop=observations.ray_stop[:, ::-1], gain_seen=observations.gain_seen[:, ::-1],
        )
        history, mapped = mapper.update_rays(
            state.history, _map_pose(state.pose, _covariance(state.covariance)), inputs, rays, graph_only=True,
        )
        scan_count, last_scan_tick = _scan_signature(state.places)
        target = None if inputs.mission is None else inputs.mission.target
        cache = (
            mapped.graph, state.pose, inputs.frame_index, state.current, state.last_safe,
            target, scan_count, last_scan_tick, state.height, state.optics, state.prior_scale,
        )
        return replace(state, fusion=fusion, planning_fusion=planning_fusion, history=history,
                       graph_cache=cache), mapped.graph

    @staticmethod
    def _reusable_graph(state: TopometricState, inputs: UnderstandingInputs) -> PlaceGraph | None:
        cache = state.graph_cache
        if cache is None:
            return None
        (graph, cached_pose, cached_tick, cached_current, cached_safe, cached_target,
         cached_scans, cached_scan_tick, cached_height, cached_optics, cached_scale) = cache
        if (state.current != cached_current or state.last_safe != cached_safe
                or state.height != cached_height or state.optics != cached_optics
                or state.prior_scale != cached_scale):
            return None
        if inputs.frame_index - cached_tick >= 4:
            return None
        if _scan_signature(state.places) != (cached_scans, cached_scan_tick):
            return None
        mission = inputs.mission
        if mission is not None and (mission.abandoned is not None or mission.target != cached_target):
            return None
        recovery = inputs.recovery
        if recovery is not None and recovery.status in ("escalated", "stuck"):
            return None
        delta = state.pose.relative_to(cached_pose)
        if math.hypot(delta.x, delta.z) >= ACQUIRE_TRAVEL or abs(delta.heading) >= ACQUIRE_TURN:
            return None
        return graph

    def _envelope(
        self, state: TopometricState, current: Scan | None = None,
    ) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
        return build_polar_envelope(
            state.pose, state.places, height=state.height, optics=state.optics, far=VIEW_RANGE,
            radius=self.radius, scale=state.prior_scale, tick=state.frame_index,
            mapped=MappedFloor(self.grid, state.fusion.observations), current=current,
            margins=floor_margins(state.covariance),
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
        known_contacts, clamped = _confirmed_contacts(state.frame_index, inputs.frame_index, contacts)
        odometry = integrate(
            state.pose, state.timestamp_ms, inputs.timestamp_ms, calibration.kinematics, applications=inputs.controls,
            command=state.command, pending=state.pending, clamped=clamped, frame_end_delivery=self.frame_end_delivery,
        )
        image_size = None if inputs.tracks is None else inputs.tracks.image_size
        acq_optics = _column_optics(inputs, state, optics)
        columns = None if acq_optics is None else floor_columns(
            inputs.boundary, acq_optics, far=VIEW_RANGE, height=height, image_size=image_size,
        )
        scan = Scan(Pose(), inputs.frame_index)
        if columns is not None:
            scan = replace(scan, rays=encode_columns(columns, np.zeros(len(columns.ranges), np.int8)),
                           epoch=columns.epoch, optics=acq_optics, image_size=image_size)

        localization = self._register(
            state, odometry, scan, next(place for place in state.places if place.place_id == state.current),
            height=height, optics=optics,
        )
        evidence, anchors = None, ()
        if columns is not None:
            evidence, anchors, scan = _arbitrate_scan(
                state, inputs, scan, columns, pose=localization.pose,
                motion=odometry.pose.relative_to(state.pose),
                clearance=clearance, clamped=clamped, resolution=self.grid.resolution,
            )

        scan = _record_motion(scan, localization.pose, odometry, known_contacts, certify_start=initial and not clamped)
        state = self._record(state, localization.pose, localization.covariance, scan, localization.overlap,
                             height=height, optics=optics)
        state = replace(state, pose=localization.pose, covariance=localization.covariance, timestamp_ms=inputs.timestamp_ms,
                        frame_index=inputs.frame_index, command=odometry.command, pending=odometry.pending,
                        evidence=evidence, track_anchors=anchors, height=height, optics=optics,
                        prior_scale=1.0 if clearance is None else clearance.quantile)
        return state, columns, scan, localization.overlap

    @staticmethod
    def _view(columns: Columns | None) -> g.GridView:
        fov = math.pi / 2 if columns is None else float(np.ptp(columns.bearings))
        near = VIEW_RANGE if columns is None else float(columns.near.min())
        return g.GridView(fov, near, VIEW_RANGE, rays_per_degree=0.5, range_step_cells=1.0, facing_step=0.05)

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
    ) -> tuple[OriginFix, int | None, tuple[Pose, OriginFix] | None]:
        pose, covariance, height = state.pose, state.covariance, state.height
        optics = state.optics
        if math.hypot(pose.x, pose.z) > CAPTURE_RADIUS:
            return (OriginFix(pose.x, pose.z, pose.heading, _covariance(covariance), "graph", 0, True),
                    state.last_registration, state.origin_registration)
        origin = state.places[0]
        estimation = contour(scan, height, optics, far=VIEW_RANGE)
        # A newly collected scan cannot independently corroborate its own pose. Places that were anchored
        # beside the origin carry views of it from other headings.
        nearby = sorted(
            (p for p in state.places[1:] if math.hypot(p.pose.x, p.pose.z) <= CAPTURE_RADIUS),
            key=lambda p: math.hypot(pose.x - p.pose.x, pose.z - p.pose.z) + 0.5 * abs(math.remainder(pose.heading - p.pose.heading, math.tau)),
        )[:2]
        for place in (origin, *nearby):
            local = pose.relative_to(place.pose)
            # The origin is what the vehicle saw at the start, not what it archived there on a later visit.
            reference = (_first_reference(place, height, optics, before_tick=tick) if place is origin
                         else _reference(place, local, height, optics, before_tick=tick))
            fit = None if reference is None else register(estimation, reference, local,
                                                          min_information=ORIGIN_MIN_INFORMATION)
            if fit is not None and fit.valid:
                fixed = place.pose.compose(fit.pose)
                covariance = np.asarray(fit.covariance)
                if place is not origin:
                    rotate = np.eye(3)
                    rotate[:2, :2] = rotation(place.pose.heading)
                    covariance = np.asarray(place.covariance).reshape(3, 3) + rotate @ covariance @ rotate.T
                fix = OriginFix(fixed.x, fixed.z, fixed.heading, _covariance(covariance), "ray_registration", 0, True)
                return fix, tick, (pose, fix)
        age = tick if state.last_registration is None else tick - state.last_registration
        if state.origin_registration is not None and age <= ORIGIN_FIX_CARRY:
            # Odometry since the registration, applied to the registered pose.
            then, fix = state.origin_registration
            carried = Pose(fix.x, fix.z, fix.heading).compose(pose.relative_to(then))
            return (OriginFix(carried.x, carried.z, carried.heading, fix.covariance, "ray_registration", age, True),
                    state.last_registration, state.origin_registration)
        return (OriginFix(pose.x, pose.z, pose.heading, _covariance(covariance), "graph", max(1, age), True),
                state.last_registration, state.origin_registration)

    def _record(
        self, state: TopometricState, pose: Pose, covariance: np.ndarray, scan: Scan, overlap: float, *,
        height: float | None = None, optics: Optics | None = None,
    ) -> TopometricState:
        places, current, links = self._select_place(
            state, pose, covariance, scan, overlap, height=height, optics=optics,
        )
        position, heading = floor_margins(covariance)
        scan = replace(scan, pose=pose.relative_to(current.pose), floor_position_margin=position,
                       floor_heading_margin=heading)
        latest = current.scans[-1] if current.scans else None
        if _new_acquisition(scan, current.scans):
            current = replace(current, scans=(*current.scans, scan))
        elif scan.footprint and latest is not None:
            current = replace(current, scans=(*current.scans[:-1], _with_path(latest, scan)))
        places[current.place_id] = current
        last_safe = current.place_id if scan.footprint else state.last_safe
        return replace(state, places=self._bounded(tuple(places.values())), current=current.place_id,
                       last_safe=last_safe, portals=tuple((a, b, count) for (a, b), count in links.items()))

    def _select_place(
        self, state: TopometricState, pose: Pose, covariance: np.ndarray, scan: Scan, overlap: float, *,
        height: float | None, optics: Optics | None,
    ) -> tuple[dict[str, Keyframe], Keyframe, dict[tuple[str, str], int]]:
        places = {place.place_id: place for place in state.places}
        current = places[state.current]
        links = {(a, b): count for a, b, count in state.portals}
        relative = pose.relative_to(current.pose)
        moved = math.hypot(relative.x, relative.z) >= MIN_KEYFRAME_TRAVEL or abs(relative.heading) >= MIN_KEYFRAME_TURN
        crossed = _crossed_portal(state.pose, pose, current, places, links)
        nearest = min(places.values(), key=lambda place: math.hypot(pose.x - place.pose.x, pose.z - place.pose.z))
        nearest_distance = math.hypot(pose.x - nearest.pose.x, pose.z - nearest.pose.z)
        limit = min(MAX_PLACES, (self.max_map_bytes - HISTORY_RESERVE) // 3600)
        linked = (current.place_id, nearest.place_id) in links or (nearest.place_id, current.place_id) in links
        can_revisit = (
            nearest.place_id != current.place_id and nearest_distance <= MIN_KEYFRAME_TRAVEL
            and (linked or nearest_distance <= self.radius
                 or _can_revisit(scan, pose, nearest, height=height, optics=optics))
        )
        if crossed is not None:
            _traversed(links, state.current, crossed)
            return places, places[crossed], links
        if can_revisit:
            _traversed(links, current.place_id, nearest.place_id)
            return places, nearest, links
        if ((moved and overlap < MIN_OVERLAP and nearest_distance >= MIN_KEYFRAME_TRAVEL)
                or nearest_distance >= PLACE_SPACING) and len(places) < limit:
            new = Keyframe(f"place-{len(places)}", pose, _covariance(covariance))
            _traversed(links, current.place_id, new.place_id)
            return places, new, links
        return places, current, links

    def _bounded(self, places: tuple[Keyframe, ...]) -> tuple[Keyframe, ...]:
        """Protect each registration reference and thin the most redundant non-reference scans first."""
        remaining = self.max_map_bytes - HISTORY_RESERVE - len(places) * 800
        used = sum(scan.cost for place in places for scan in place.scans)
        if used <= remaining:
            return places
        remaining = int(BOUNDED_FILL * remaining)
        candidates: list[tuple[float, int, str, int, int]] = []
        for place in places:
            scans = place.scans
            for i, scan in enumerate(scans):
                if i == 0:
                    continue
                nearest_neighbor = min(
                    (
                        math.hypot(scan.pose.x - other.pose.x, scan.pose.z - other.pose.z)
                        + 0.5 * abs(math.remainder(scan.pose.heading - other.pose.heading, math.tau))
                        for j, other in enumerate(scans) if j != i
                    ),
                    default=math.inf,
                )
                candidates.append((nearest_neighbor, scan.tick, place.place_id, i, scan.cost))
        candidates.sort()
        remove: set[tuple[str, int]] = set()
        for _, _, name, index, cost in candidates:
            if used <= remaining:
                break
            remove.add((name, index))
            used -= cost
        return tuple(replace(place, scans=tuple(scan for i, scan in enumerate(place.scans)
                                                if (place.place_id, i) not in remove)) for place in places)

    def _fuse(self, state: TopometricState) -> tuple[Observations, FusionCache]:
        return project_incremental(state.fusion, self.grid, state.places, height=state.height, optics=state.optics,
                                   far=VIEW_RANGE, radius=self.radius, scale=state.prior_scale)

    def _fuse_planning(self, state: TopometricState) -> tuple[Observations, FusionCache]:
        # Wall faces occlude hypothetical gain rays at their far bound (range plus two deviations), so the
        # ambiguous band before each stays gainable. A parallax-verified face occludes however far it was
        # measured; one parallax has not resolved occludes only within the frontier gain range (the mapper's
        # full_speed is 1.0, _build_graph, so GAIN_RANGE action-seconds is GAIN_RANGE map units).
        # Floor imaged at a cell centre is kept for gain counting only (Observations.gain_seen).
        return project_incremental(state.planning_fusion, self.grid, state.places, height=state.height,
                                   optics=state.optics, far=VIEW_RANGE, radius=self.radius, scale=state.prior_scale,
                                   place_relative=True, stop_range=GAIN_RANGE, gain_floor=True)

    def _project(self, state: TopometricState) -> Observations:
        return self._fuse(state)[0]

    def belief_raster(self, state: TopometricState) -> g.BeliefRaster:
        return self._belief_raster(self._fuse_planning(state)[0])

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
) -> tuple[BearingEvidence, tuple[TrackAnchor, ...], Scan]:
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
        clearance_scale=scale, anchors=state.track_anchors if comparable and not clamped else (),
        prev_pose=state.pose, tick=inputs.frame_index,
    )
    floor = b"" if rays is None else encode_floor(columns, rays, result.floor, far=VIEW_RANGE, scale=scale, resolution=resolution)
    anchors = result.anchors if comparable and not clamped else ()
    return result.evidence, anchors, replace(scan, rays=encode_columns(columns, result.labels, result.boundary),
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


def _scan_signature(places: tuple[Keyframe, ...]) -> tuple[int, int]:
    count = 0
    latest = -1
    for place in places:
        count += len(place.scans)
        if place.scans and place.scans[-1].tick > latest:
            latest = place.scans[-1].tick
    return count, latest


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


def _first_reference(place: Keyframe, height: float | None, optics: Optics | None, *, before_tick: int) -> Contour | None:
    """The earliest of a place's scans that makes a usable registration target."""
    if height is None:
        return None
    for scan in sorted((scan for scan in place.scans if scan.rays and scan.tick < before_tick), key=lambda s: s.tick):
        rays = contour(scan, height, optics, far=VIEW_RANGE)
        if len(rays.points) >= 6 and rays.connected.sum() >= 2:
            return rays
    return None


def _can_revisit(
    scan: Scan, pose: Pose, target: Keyframe, *, height: float | None, optics: Optics | None,
) -> bool:
    if height is None or optics is None or not scan.rays:
        return False
    local = pose.relative_to(target.pose)
    reference = _reference(target, local, height, optics)
    if reference is None:
        return False
    fit = register(contour(scan, height, optics, far=VIEW_RANGE), reference, local)
    return fit.valid or fit.overlap >= MIN_OVERLAP


def _confirmed_contacts(
    start_tick: int, end_tick: int, contacts: Contacts,
) -> tuple[tuple[ContactEvent, ...], bool]:
    known = tuple(event for event in contacts.events if event.status == "confirmed")
    clamped = any(event.tick >= start_tick and event.tick - event.duration <= end_tick for event in known)
    return known, clamped


def _new_acquisition(scan: Scan, scans: tuple[Scan, ...]) -> bool:
    """Archive a scan only when the camera has moved enough from all retained scans in the Place."""
    if not (scan.rays or scan.footprint or scan.contacts):
        return False
    if not scans or scan.contacts:
        return True
    latest = scans[-1]
    if scan.epoch != latest.epoch or (scan.footprint and not latest.footprint) or (scan.rays and not latest.rays):
        return True
    for other in scans:
        if other.epoch != scan.epoch:
            continue
        motion = scan.pose.relative_to(other.pose)
        if math.hypot(motion.x, motion.z) < ACQUIRE_TRAVEL and abs(motion.heading) < ACQUIRE_TURN:
            if not scan.floor_rays or other.floor_rays:
                return False
    return True


def _with_path(latest: Scan, scan: Scan) -> Scan:
    """Keep the footprint a skipped scan drove through, in the frame of the scan that stands in for it."""
    kept = np.frombuffer(latest.footprint, dtype="<i2").reshape(-1, 2) / SCALE
    driven = scan.pose.points(np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / SCALE)
    driven = (driven - (latest.pose.x, latest.pose.z)) @ rotation(latest.pose.heading)
    path = np.concatenate((kept, driven))
    _, first = np.unique(np.rint(path / PATH_BIN).astype(np.int64), axis=0, return_index=True)
    path = path[np.sort(first)]
    if len(path) > MAX_PATH_POINTS:
        path = path[np.linspace(0, len(path) - 1, MAX_PATH_POINTS, dtype=int)]
    return replace(latest, footprint=np.rint(path * SCALE).clip(-32768, 32767).astype("<i2").tobytes())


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
