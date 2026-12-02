"""Understanding providers that read the simulator instead of the camera.

Each implements a provider protocol from
``implementations.decision_cycle.memory.shared.spatial_understanding.providers``
and reads the trial's ``Trajectory``: the true pose, the true scene, and the
commands in force. They behave like perfect estimators, not omniscient ones.
SLAM maps only what the camera has had in view, so the strategy still has to
discover the space. Calibration, contacts and the clearance scale are exact.
"""

from __future__ import annotations

import math
from collections import deque
from dataclasses import dataclass, field, replace

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    ContactEvent,
    Frontier,
    Kinematics,
    OriginFix,
    Place,
    PlaceGraph,
    Portal,
    Progress,
    RiskBudget,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics
from scripts.spatial_benchmark import geometry as g
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import (
    Trajectory,
    TruthFrame,
    contact_bearing_and_severity,
    relative_pose,
    wrap,
)

VIEW_RANGE = 3.0  # action-seconds the oracle camera maps
PLACE_SPACING = 0.3  # action-seconds between breadcrumb places
CAPTURE_RADIUS = 1.0  # action-seconds around place 0 where the origin fix is a registration
ENVELOPE_BEARINGS = 72
SIGMA = 0.01  # action-seconds of clearance uncertainty
MIN_FRONTIER_CELLS = 6
FRONTIER_MATCH = 0.75  # metres: a frontier keeps its identity while its target moves less
FACING_RADIUS = 0.5  # metres around a frontier's edge whose unseen cells set its facing
NATS_PER_CELL = math.log(2.0)  # an unseen cell is an even bet between free and occupied
SURVEY_RADIUS = 1.0  # action-seconds around a place its survey covers
SURVEY_SECTORS = 8
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
THIN = 0.12  # metres: obstacles thinner than this are thin hazards
ANCHOR_MARGIN = 0.08  # metres a place's straight drive to a frontier keeps clear of anything not standable
STANDOFFS = (0.25, 0.15, 0.08, 0.0)  # action-seconds a frontier's point may stand back from its edge, tried in order
PROGRESS_WINDOW = 60  # ticks
STUCK_COMMANDED = 0.5  # action-seconds commanded over the window before progress is judged
STUCK_RATIO = 0.15  # net displacement below this share of the commanded travel suggests being stuck


@dataclass
class SlamState:
    observed: np.ndarray
    places: list[tuple[str, float, float, float]] = field(default_factory=list)  # id, world x, z, heading
    surveys: dict[str, tuple[float, ...]] = field(default_factory=dict)
    portals: dict[tuple[str, str], int] = field(default_factory=dict)  # traversals
    current: str = "place-0"
    closures: int = 0
    frontiers: list[tuple[str, float, float]] = field(default_factory=list)  # id, world target
    next_frontier: int = 1
    failed: dict[str, int] = field(default_factory=dict)
    blacklist: dict[str, int] = field(default_factory=dict)
    handled_episodes: set[tuple[str, str]] = field(default_factory=set)


class OracleSlam:
    """Topometric SLAM with exact geometry of everything the camera has seen."""

    def __init__(self, trajectory: Trajectory) -> None:
        scene = trajectory.scene
        self.trajectory = trajectory
        self.grid = g.floor_grid(scene)
        self.occluders = g.rasterize(scene, self.grid, colliding_only=False)
        self.colliders = g.rasterize(scene, self.grid, colliding_only=True)
        self.edges = g.inside_edges(self.grid, scene.radius)
        self.thin = self._thin_cells()
        self.centres = self.grid.centres()

    def update(self, state, inputs: UnderstandingInputs, *, calibration, contacts, clearance):
        pose = self.trajectory.latest.pose
        if state is None:
            state = SlamState(np.full(self.grid.shape, g.UNKNOWN, np.int8))
        self._observe(state, pose)
        self._apply_recovery(state, inputs)
        standable, maybe = self._footprint(state.observed)
        self._anchor_places(state, pose)
        distance = g.wavefront(standable, self._seed(standable, pose))
        space = cv2.distanceTransform((state.observed != g.OCCUPIED).astype(np.uint8), cv2.DIST_L2, 5)
        graph = PlaceGraph(
            places=tuple(self._place(state, entry) for entry in state.places),
            portals=tuple(self._portal(state, space, pair, count) for pair, count in state.portals.items()),
            frontiers=self._frontiers(state, standable, maybe, distance, pose),
            current_place=state.current, last_safe_place=state.current, accepted_closures=state.closures,
        )
        x, z, heading = self.trajectory.relative(pose)
        fix = OriginFix(
            x, z, heading, (0.0,) * 9,
            source="ray_registration" if math.hypot(x, z) <= CAPTURE_RADIUS else "graph", age=0, valid=True,
        )
        envelope = self._envelope(state.observed, pose)
        return state, SlamEstimate(graph=graph, envelope=envelope, origin_fix=fix, needs=(), aperture_limited=False)

    # Observation ---------------------------------------------------------------

    def _observe(self, state: SlamState, pose: SimPose) -> None:
        scene = self.trajectory.scene
        floor, walls = g.visible(scene, self.grid, self.occluders, pose, VIEW_RANGE * scene.full_speed)
        observed = state.observed
        observed[floor & (observed != g.OCCUPIED)] = g.FREE
        observed[walls] = g.OCCUPIED  # boundary walls do not collide but still bound the floor
        body = self._near(pose, scene.radius + 2 * self.grid.resolution)
        observed[body & ~self.colliders] = g.FREE

    def _footprint(self, observed: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        """Cells where the disk is known to fit, and cells where it might once more is seen."""
        radius = self.trajectory.scene.radius
        blocked = g.within_radius(observed == g.OCCUPIED, radius) | ~self.edges
        unknown = g.within_radius(observed == g.UNKNOWN, radius)
        return ~blocked & ~unknown, ~blocked & unknown

    def _seed(self, standable: np.ndarray, pose: SimPose) -> tuple[int, int]:
        """The body's cell, or the nearest standable cell when the body grazes an obstacle."""
        cell = self.grid.cell(pose.x, pose.z)
        if standable[cell]:
            return cell
        candidates = np.argwhere(standable & self._near(pose, 4 * self.trajectory.scene.radius + 0.2))
        if not len(candidates):
            return cell
        nearest = np.argmin(np.hypot(candidates[:, 0] - cell[0], candidates[:, 1] - cell[1]))
        return int(candidates[nearest, 0]), int(candidates[nearest, 1])

    # Tier 1 --------------------------------------------------------------------

    def _anchor_places(self, state: SlamState, pose: SimPose) -> None:
        scene = self.trajectory.scene
        if not state.places:
            origin = self.trajectory.origin
            state.places.append(("place-0", origin.x, origin.z, origin.heading))
        distances = [math.hypot(pose.x - x, pose.z - z) for _, x, z, _ in state.places]
        nearest = int(np.argmin(distances))
        if distances[nearest] > PLACE_SPACING * scene.full_speed:
            place_id = f"place-{len(state.places)}"
            state.places.append((place_id, pose.x, pose.z, pose.heading))
            self._link(state, state.current, place_id)
            state.current = place_id
        elif state.places[nearest][0] != state.current:
            pair = tuple(sorted((state.current, state.places[nearest][0])))
            if pair not in state.portals:
                state.closures += 1
            self._link(state, state.current, state.places[nearest][0])
            state.current = state.places[nearest][0]
        state.surveys[state.current] = self._survey(state, state.current)

    @staticmethod
    def _link(state: SlamState, a: str, b: str) -> None:
        pair = (a, b) if a < b else (b, a)
        state.portals[pair] = state.portals.get(pair, 0) + 1

    def _survey(self, state: SlamState, place_id: str) -> tuple[float, ...]:
        _, px, pz, heading = next(entry for entry in state.places if entry[0] == place_id)
        xs, zs = self.centres
        dx, dz = xs - px, zs - pz
        within = np.hypot(dx, dz) <= SURVEY_RADIUS * self.trajectory.scene.full_speed
        bearing = np.mod(heading - np.arctan2(dz, dx), math.tau)  # counterclockwise from the place's heading
        sector = np.minimum((bearing / math.tau * SURVEY_SECTORS).astype(int), SURVEY_SECTORS - 1)
        seen = state.observed != g.UNKNOWN
        totals = np.bincount(sector[within], minlength=SURVEY_SECTORS)
        known = np.bincount(sector[within & seen], minlength=SURVEY_SECTORS)
        return tuple(float(k / t) if t else 1.0 for k, t in zip(known, totals, strict=True))

    def _place(self, state: SlamState, entry: tuple[str, float, float, float]) -> Place:
        place_id, x, z, heading = entry
        rx, rz, rheading = relative_pose(self.trajectory.origin, SimPose(0, x, z, heading),
                                         self.trajectory.scene.full_speed)
        return Place(place_id, rx, rz, rheading, (0.0,) * 9, state.surveys.get(place_id, (0.0,) * SURVEY_SECTORS),
                     is_origin=place_id == "place-0")

    def _portal(self, state: SlamState, space: np.ndarray, pair: tuple[str, str], traversals: int) -> Portal:
        """A traversed link; its width is twice the narrowest gap to a seen obstacle along it."""
        scene = self.trajectory.scene
        a, b = (next(entry for entry in state.places if entry[0] == name) for name in pair)
        steps = np.linspace(0.0, 1.0, 16)
        i, j, _ = self.grid.cells(a[1] + (b[1] - a[1]) * steps, a[2] + (b[2] - a[2]) * steps)
        width = 2.0 * float(space[i, j].min()) * self.grid.resolution
        bearing = wrap(a[3] - math.atan2(b[2] - a[2], b[1] - a[1]))
        return Portal(
            f"portal:{pair[0]}:{pair[1]}", pair, width / scene.turn_radius, 0.0, bearing, 1.0, traversals, 0, 0,
            blocked_belief=1.0 / (2.0 + traversals), blacklist_until=0,
        )

    def _frontiers(self, state: SlamState, standable: np.ndarray, maybe: np.ndarray, distance: np.ndarray,
                   pose: SimPose) -> tuple[Frontier, ...]:
        """Standable cells bordering ones the disk might reach once seen, grouped and tracked by identity.

        A frontier's edge cell is its reachable cell nearest the middle of its
        edge, so it stays put while the body moves, and it faces the unseen cells
        around that cell. Along a shadow cast by a doorway's jamb, the middle of
        the edge lies inside the room, where the camera can see behind the wall.
        Its point stands back from the edge where a place can drive to it
        straight (``_viewpoint``). Its reach is the path to the point plus the
        turn at minimum radius that facing takes. Its gain is the entropy of the
        unseen regions it opens onto.
        """
        scene = self.trajectory.scene
        edge = standable & g.within_radius(maybe, 1.5 * self.grid.resolution)
        unknown = state.observed == g.UNKNOWN
        regions = self._unknown_regions(unknown)
        roomy = standable & ~g.within_radius(~standable, ANCHOR_MARGIN)
        found: list[tuple[str, float, float]] = []
        frontiers = []
        unmatched = list(state.frontiers)
        for cells in g.clusters(edge, min_cells=MIN_FRONTIER_CELLS):
            reach = distance[cells[:, 0], cells[:, 1]]
            reachable = np.isfinite(reach)
            centre = cells.mean(axis=0)
            offset = np.hypot(cells[:, 0] - centre[0], cells[:, 1] - centre[1])
            index = int(np.argmin(np.where(reachable, offset, np.inf) if reachable.any() else offset))
            cell = (int(cells[index, 0]), int(cells[index, 1]))
            wx, wz = self.grid.centre(*cell)
            frontier_id = self._identity(state, unmatched, wx, wz)
            found.append((frontier_id, wx, wz))
            failures = state.failed.get(frontier_id, 0)
            status = ("unreachable" if not reachable.any() else
                      "unresolved" if failures >= UNRESOLVED_AFTER else "open")
            facing = self._facing(unknown, cell, pose)
            point, anchor = self._viewpoint(state, roomy, distance, cell, facing)
            px, pz = self.grid.centre(*point)
            path = float(distance[point]) if np.isfinite(distance[point]) else float(reach[index])
            approach = pose.heading if path <= scene.turn_radius else math.atan2(pz - pose.z, px - pose.x)
            turn = scene.turn_radius * abs(wrap(facing - approach))
            x, z, _ = relative_pose(self.trajectory.origin, SimPose(0, px, pz, 0.0), scene.full_speed)
            frontiers.append(Frontier(
                frontier_id, anchor, x, z,
                wrap(self.trajectory.origin.heading - facing), "open_sector", self._gain(regions, cells),
                scene.action_seconds(path + turn) if reachable.any() else math.inf, 0.0, status, failures,
                state.blacklist.get(frontier_id, 0),
            ))
        state.frontiers = found
        return tuple(frontiers)

    def _unknown_regions(self, unknown: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        """Each cell's nearby unseen region, by label, and every region's size in cells."""
        _, labels, stats, _ = cv2.connectedComponentsWithStats(unknown.astype(np.uint8), connectivity=8)
        cells = math.ceil((self.trajectory.scene.radius + 2 * self.grid.resolution) / self.grid.resolution)
        kernel = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * cells + 1, 2 * cells + 1))
        nearby = cv2.dilate(labels.astype(np.uint16), kernel)
        sizes = stats[:, cv2.CC_STAT_AREA].copy()
        sizes[0] = 0  # label 0 is everything already seen
        return nearby, sizes

    @staticmethod
    def _gain(regions: tuple[np.ndarray, np.ndarray], cells: np.ndarray) -> float:
        nearby, sizes = regions
        labels = np.unique(nearby[cells[:, 0], cells[:, 1]])
        return NATS_PER_CELL * float(sizes[labels].sum())

    def _facing(self, unknown: np.ndarray, cell: tuple[int, int], pose: SimPose) -> float:
        """The world heading from ``cell`` toward the unseen cells around it."""
        half = int(FACING_RADIUS / self.grid.resolution)
        nx, nz = self.grid.shape
        i0, j0 = max(cell[0] - half, 0), max(cell[1] - half, 0)
        window = np.argwhere(unknown[i0:min(cell[0] + half + 1, nx), j0:min(cell[1] + half + 1, nz)])
        wx, wz = self.grid.centre(*cell)
        if not len(window):
            return math.atan2(wz - pose.z, wx - pose.x)
        ux, uz = self.grid.centre(int(window[:, 0].mean()) + i0, int(window[:, 1].mean()) + j0)
        return math.atan2(uz - wz, ux - wx)

    def _identity(self, state: SlamState, unmatched: list[tuple[str, float, float]], wx: float, wz: float) -> str:
        best = min(unmatched, key=lambda entry: math.hypot(entry[1] - wx, entry[2] - wz), default=None)
        if best is not None and math.hypot(best[1] - wx, best[2] - wz) <= FRONTIER_MATCH:
            unmatched.remove(best)
            return best[0]
        state.next_frontier += 1
        return f"frontier-{state.next_frontier - 1}"

    def _viewpoint(self, state: SlamState, roomy: np.ndarray, distance: np.ndarray, cell: tuple[int, int],
                   facing: float) -> tuple[tuple[int, int], str]:
        """Where to stand for a frontier, and the place a straight drive there starts from.

        A frontier's edge lies on the shadow of whatever hid the space beyond,
        so the straight line that saw it grazes that obstacle. Standing back from
        the edge against the facing moves the point into the seen side, where a
        place's straight drive to it clears the obstacle. The largest standoff a
        place can reach straight wins; with none, the edge itself and the current
        place.
        """
        scene = self.trajectory.scene
        wx, wz = self.grid.centre(*cell)
        ordered = sorted(state.places, key=lambda entry: math.hypot(entry[1] - wx, entry[2] - wz))
        for standoff in STANDOFFS:
            back = standoff * scene.full_speed
            i, j, inside = self.grid.cells(np.array([wx - back * math.cos(facing)]),
                                           np.array([wz - back * math.sin(facing)]))
            point = (int(i[0]), int(j[0]))
            if not inside[0] or not roomy[point] or not np.isfinite(distance[point]):
                continue
            px, pz = self.grid.centre(*point)
            anchor = next((entry[0] for entry in ordered
                           if g.segment_clear(roomy, self.grid, (entry[1], entry[2]), (px, pz))), None)
            if anchor is not None:
                return point, anchor
        return cell, state.current

    def _apply_recovery(self, state: SlamState, inputs: UnderstandingInputs) -> None:
        """A failed approach strategy reported on the previous tick counts against its target."""
        outcome = inputs.recovery
        if outcome is None or outcome.blamed is None or outcome.status not in ("escalated", "stuck"):
            return
        episode = (outcome.episode_id, outcome.status)
        if episode in state.handled_episodes:
            return
        state.handled_episodes.add(episode)
        state.failed[outcome.blamed] = state.failed.get(outcome.blamed, 0) + 1
        if outcome.blacklist_until is not None:
            state.blacklist[outcome.blamed] = outcome.blacklist_until

    # Tier 2 --------------------------------------------------------------------

    def _envelope(self, observed: np.ndarray, pose: SimPose) -> ClearanceEnvelope:
        """How far the disk can travel along each bearing before touching an obstacle or unknown space."""
        scene = self.trajectory.scene
        reach = VIEW_RANGE * scene.full_speed
        radius = scene.radius + self.grid.resolution / 2
        bearings = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
        headings = pose.heading - bearings
        directions = np.stack((np.cos(headings), np.sin(headings)), axis=1)
        normals = np.stack((-np.sin(headings), np.cos(headings)), axis=1)
        nearby = self._near(pose, reach + radius)
        occupied = observed == g.OCCUPIED
        boundary = (observed == g.UNKNOWN) & g.within_radius(observed == g.FREE, 1.5 * self.grid.resolution)
        to_obstacle, nearest = self._travel(np.argwhere(occupied & nearby), pose, directions, normals, radius, reach)
        to_unknown, _ = self._travel(np.argwhere(boundary & nearby), pose, directions, normals, radius, reach)
        to_unknown = np.minimum(to_unknown, self._to_edge(pose, directions, scene.radius, reach))
        tau = np.minimum(to_obstacle, to_unknown)
        provenance = tuple("parallax_verified" if obstacle <= unknown else "abstain"
                           for obstacle, unknown in zip(to_obstacle, to_unknown, strict=True))
        thin = tuple(bool(cell is not None and self.thin[cell]) for cell in nearest)
        return ClearanceEnvelope(
            bearings=tuple(float(value) for value in bearings),
            tau=tuple(scene.action_seconds(float(value)) for value in tau),
            sigma=(SIGMA,) * ENVELOPE_BEARINGS, provenance=provenance, thin_hazard=thin,
            zero_parallax=(False,) * ENVELOPE_BEARINGS,
        )

    def _travel(self, cells: np.ndarray, pose: SimPose, directions: np.ndarray, normals: np.ndarray,
                radius: float, reach: float) -> tuple[np.ndarray, list[tuple[int, int] | None]]:
        bearings = len(directions)
        if not len(cells):
            return np.full(bearings, reach), [None] * bearings
        xs, zs = self.centres
        offsets = np.stack((xs[cells[:, 0], cells[:, 1]] - pose.x, zs[cells[:, 0], cells[:, 1]] - pose.z), axis=1)
        along = offsets @ directions.T
        across = offsets @ normals.T
        touching = (np.abs(across) < radius) & (along > 0)
        travel = np.where(touching, along - np.sqrt(np.maximum(radius ** 2 - across ** 2, 0.0)), np.inf)
        first = travel.argmin(axis=0)
        distance = np.clip(travel[first, np.arange(bearings)], 0.0, reach)
        nearest = [(int(cells[index, 0]), int(cells[index, 1])) if np.isfinite(travel[index, k]) else None
                   for k, index in enumerate(first)]
        return distance, nearest

    def _to_edge(self, pose: SimPose, directions: np.ndarray, radius: float, reach: float) -> np.ndarray:
        """Travel before the disk would leave the mapped rectangle, beyond which nothing is known."""
        half = np.array([self.grid.columns / 2 - radius, self.grid.rows / 2 - radius])
        position = np.array([pose.x, pose.z])
        with np.errstate(divide="ignore", invalid="ignore"):
            limits = np.where(directions > 0, (half - position) / directions,
                              np.where(directions < 0, (-half - position) / directions, np.inf))
        return np.clip(limits.min(axis=1), 0.0, reach)

    def _near(self, pose: SimPose, radius: float) -> np.ndarray:
        xs, zs = self.centres
        return np.hypot(xs - pose.x, zs - pose.z) <= radius

    def _thin_cells(self) -> np.ndarray:
        scene = self.trajectory.scene
        thin = np.zeros(self.grid.shape, bool)
        for box in scene.boxes:
            if box.collides and min(box.width, box.depth) < THIN:
                thin |= g.rasterize(replace(scene, boxes=(box,)), self.grid, colliding_only=True)
        return thin


class OracleCalibration:
    """The true kinematics and optics, known from the first tick."""

    def __init__(self, trajectory: Trajectory) -> None:
        scene = trajectory.scene
        turn_radius = scene.action_seconds(scene.turn_radius)
        lag = 1.0 / scene.fps  # a command takes effect at the next frame boundary
        self.calibration = Calibration(
            optics=Optics(focal=240.0 / math.tan(scene.vertical_fov / 2), distortion=scene.barrel_distortion,
                          pitch=scene.camera_pitch, roll=0.0, covariance=(0.0,) * 16, epoch=1),
            kinematics=Kinematics(1.0, 1.0, 1.0 / turn_radius, 1.0 / turn_radius, 0.0, lag, 1.0, turn_radius),
            cold_optics=False, unexcited_axes=(), needs=(),
        )

    def update(self, state, inputs: UnderstandingInputs, *, contacts):
        return state, self.calibration


@dataclass
class ContactState:
    next_frame: int = 1
    events: int = 0
    contacts: int = 0
    travelled: float = 0.0  # action-seconds
    window: deque = field(default_factory=lambda: deque(maxlen=PROGRESS_WINDOW))  # (commanded, pose after)


class OracleContacts:
    """Every contact the simulator registers, confirmed at once with its true bearing and severity."""

    def __init__(self, trajectory: Trajectory) -> None:
        self.trajectory = trajectory

    def update(self, state, inputs: UnderstandingInputs, *, calibration, slam):
        scene, frames = self.trajectory.scene, self.trajectory.frames
        state = state or ContactState()
        fresh = frames[state.next_frame:]
        commanded = sum(abs(frame.throttle) for frame in fresh) / scene.fps
        state.travelled += sum(scene.action_seconds(math.hypot(b.pose.x - a.pose.x, b.pose.z - a.pose.z))
                               for a, b in zip(frames[state.next_frame - 1:], fresh, strict=False))
        state.window.append((commanded, frames[-1].pose))
        events = []
        for index, frame in enumerate(fresh, start=state.next_frame):
            if frame.contact and not frames[index - 1].contact:
                state.events += 1
                state.contacts += 1
                events.append(self._event(state.events, frame, inputs))
        state.next_frame = len(frames)
        window_commanded = sum(item[0] for item in state.window)
        start = state.window[0][1] if len(state.window) == state.window.maxlen else self.trajectory.origin
        end = frames[-1].pose
        achieved = scene.action_seconds(math.hypot(end.x - start.x, end.z - start.z))
        progress = Progress(PROGRESS_WINDOW, window_commanded, achieved,
                            stuck_suspected=window_commanded >= STUCK_COMMANDED and achieved < STUCK_RATIO * window_commanded)
        rate = state.contacts / max(state.travelled, 1e-6)
        risk = RiskBudget(rate, 0.0, rate, rate_budget=0.02, eps_explore=0.02, probe_allowance=0.25)
        return state, Contacts(tuple(events), progress, risk, freeze_until=inputs.frame_index)

    def _event(self, number: int, frame: TruthFrame, inputs: UnderstandingInputs) -> ContactEvent:
        bearing, severity = contact_bearing_and_severity(self.trajectory.scene, frame)
        return ContactEvent(
            f"contact-{number}", inputs.frame_index, "confirmed", "bump", bearing, severity, 1.0,
            None if inputs.mission is None else inputs.mission.target, probe=False, duration=1,
        )


class OracleClearanceScale:
    """The oracle's sigma is already exact, so the conformal quantile stays at one."""

    def update(self, state, inputs: UnderstandingInputs, *, slam, contacts):
        return state, ClearanceScale(quantile=1.0, miscoverage=0.05)
