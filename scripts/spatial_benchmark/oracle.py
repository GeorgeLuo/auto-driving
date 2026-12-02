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
from collections.abc import Iterator
from dataclasses import dataclass, field, replace

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    ContactEvent,
    EpistemicNeed,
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
STEERING_SAMPLES = 101
SIGMA = 0.01  # action-seconds of clearance uncertainty
MIN_FRONTIER_CELLS = 6
FRONTIER_MATCH = 0.4  # metres: a frontier keeps its identity while its edge moves less
FACING_RADIUS = 0.5  # metres around a frontier's edge whose unseen cells set its facing
NATS_PER_CELL = math.log(2.0)  # an unseen cell is an even bet between free and occupied
SURVEY_RADIUS = 1.0  # action-seconds around a place its survey covers
SURVEY_SECTORS = 8
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
THIN = 0.12  # metres: obstacles thinner than this are thin hazards
STANDOFFS = (0.0, 0.15, 0.3)  # candidate distances from the edge, in action-seconds
PROGRESS_WINDOW = 25  # ticks
STUCK_COMMANDED = 0.5  # action-seconds commanded over the window before progress is judged
STUCK_RATIO = 0.15  # net displacement below this share of the commanded travel suggests being stuck
VIEW_CACHE_SIZE = 512


@dataclass
class SlamState:
    observed: np.ndarray
    inferred_clear: np.ndarray
    next_footprint_frame: int = 0
    places: list[tuple[str, float, float, float]] = field(default_factory=list)  # id, world x, z, heading
    surveys: dict[str, tuple[float, ...]] = field(default_factory=dict)
    portals: dict[tuple[str, str], int] = field(default_factory=dict)  # traversals
    current: str = "place-0"
    closures: int = 0
    frontiers: list[tuple[str, float, float]] = field(default_factory=list)  # id, world target
    next_frontier: int = 1
    failed: dict[str, int] = field(default_factory=dict)
    blacklist: dict[str, int] = field(default_factory=dict)
    handled_episodes: set[str] = field(default_factory=set)
    previous_target: str | None = None
    view_rays: dict[tuple[tuple[int, int], float], np.ndarray] = field(default_factory=dict)


class OracleSlam:
    """Topometric SLAM with exact geometry of everything the camera has seen."""

    def __init__(self, trajectory: Trajectory) -> None:
        scene = trajectory.scene
        self.trajectory = trajectory
        self.grid = g.floor_grid(scene)
        self.occluders = g.rasterize(scene, self.grid, colliding_only=False)
        self.edges = g.inside_edges(self.grid, scene.radius)
        # Use the same obstacle clearance for viewpoint reachability and motion.
        # Native boxes grow along both local axes, including at rotated corners.
        self.obstacle_radius = math.sqrt(2) * scene.radius + self.grid.resolution * math.sqrt(0.5)
        self.unknown_radius = scene.radius
        self.thin = self._thin_cells()
        self.centres = self.grid.centres()

    def update(self, state, inputs: UnderstandingInputs, *, calibration, contacts, clearance):
        pose = self.trajectory.latest.pose
        if state is None:
            state = SlamState(np.full(self.grid.shape, g.UNKNOWN, np.int8), np.zeros(self.grid.shape, bool))
        self._observe(state, pose)
        self._apply_recovery(state, inputs)
        supported = np.where((state.observed == g.UNKNOWN) & state.inferred_clear, g.FREE, state.observed)
        standable, maybe = self._footprint(supported)
        self._anchor_places(state, pose, standable)
        distance = g.wavefront(standable, self._seed(standable, pose))
        space = cv2.distanceTransform((state.observed != g.OCCUPIED).astype(np.uint8), cv2.DIST_L2, 5)
        graph = PlaceGraph(
            places=tuple(self._place(state, entry) for entry in state.places),
            portals=tuple(self._portal(state, space, pair, count) for pair, count in state.portals.items()),
            frontiers=self._frontiers(state, standable, maybe, distance, pose, supported=supported),
            current_place=state.current, last_safe_place=state.current, accepted_closures=state.closures,
        )
        x, z, heading = self.trajectory.relative(pose)
        fix = OriginFix(
            x, z, heading, (0.0,) * 9,
            source="ray_registration" if math.hypot(x, z) <= CAPTURE_RADIUS else "graph", age=0, valid=True,
        )
        envelope, needs = self._envelope(supported, pose, inputs.frame_index)
        return state, SlamEstimate(graph=graph, envelope=envelope, origin_fix=fix, needs=needs, aperture_limited=False)

    # Observation ---------------------------------------------------------------

    def _observe(self, state: SlamState, pose: SimPose) -> None:
        scene = self.trajectory.scene
        floor, walls = g.visible(scene, self.grid, self.occluders, pose, VIEW_RANGE * scene.full_speed,
                                 clear_prefix=state.inferred_clear)
        # A cell is supported by a collision-free footprint only if the
        # whole square was inside it at an actual simulator frame.
        frames = self.trajectory.frames
        xs, zs = self.centres
        half = self.grid.resolution / 2
        for frame in frames[state.next_footprint_frame:]:
            if not frame.contact:
                state.inferred_clear |= (np.hypot(abs(xs - frame.pose.x) + half,
                                                  abs(zs - frame.pose.z) + half) <= scene.radius)
        state.next_footprint_frame = len(frames)
        observed = state.observed
        if (walls & (observed != g.OCCUPIED)).any():
            state.view_rays.clear()
        observed[floor & (observed != g.OCCUPIED)] = g.FREE
        observed[walls] = g.OCCUPIED  # boundary walls do not collide but still bound the floor

    def _footprint(self, observed: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        """Cells where the disk is known to fit, and cells where it might once more is seen."""
        blocked = g.within_radius(observed == g.OCCUPIED, self.obstacle_radius) | ~self.edges
        unknown = g.within_radius(observed == g.UNKNOWN, self.unknown_radius)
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

    def _anchor_places(self, state: SlamState, pose: SimPose, standable: np.ndarray) -> None:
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
        elif state.places[nearest][0] != state.current and g.segment_clear(
            standable, self.grid, (pose.x, pose.z), state.places[nearest][1:3],
        ):
            current = next(entry for entry in state.places if entry[0] == state.current)
            pair = tuple(sorted((current[0], state.places[nearest][0])))
            if pair not in state.portals:
                if not g.segment_clear(standable, self.grid, current[1:3], state.places[nearest][1:3]):
                    return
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
            blocked_belief=0.0, blacklist_until=0,
        )

    def _frontiers(self, state: SlamState, standable: np.ndarray, maybe: np.ndarray, distance: np.ndarray,
                   pose: SimPose, *, supported: np.ndarray) -> tuple[Frontier, ...]:
        """Standable cells bordering ones the disk might reach once seen, grouped and tracked by identity.

        The middle of the edge gives the cluster a stable identity. Viewpoints
        sample along that edge and stand back where the camera can see past it.
        Reach includes the path to the viewpoint and the turn to face it.
        """
        scene = self.trajectory.scene
        edge = standable & g.within_radius(maybe, 1.5 * self.grid.resolution)
        unknown = supported == g.UNKNOWN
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
            point, anchor, facing, gain = self._viewpoint(
                state, cell, cells, pose, standable=standable, unknown=unknown, distance=distance,
            )
            px, pz = self.grid.centre(*point)
            path = float(distance[point]) if np.isfinite(distance[point]) else float(reach[index])
            approach = pose.heading if path <= scene.turn_radius else math.atan2(pz - pose.z, px - pose.x)
            turn = scene.turn_radius * abs(wrap(facing - approach))
            x, z, _ = relative_pose(self.trajectory.origin, SimPose(0, px, pz, 0.0), scene.full_speed)
            frontiers.append(Frontier(
                frontier_id, anchor, x, z,
                wrap(self.trajectory.origin.heading - facing), "open_sector", gain,
                scene.action_seconds(path + turn) if reachable.any() else math.inf, 0.0, status, failures,
                state.blacklist.get(frontier_id, 0),
            ))
        state.frontiers = found
        return tuple(frontiers)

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

    def _viewpoint(self, state: SlamState, middle: tuple[int, int], cells: np.ndarray, pose: SimPose, *,
                   standable: np.ndarray, unknown: np.ndarray, distance: np.ndarray,
                   ) -> tuple[tuple[int, int], str, float, float]:
        """Choose a view of the edge that pays for its approach with new information."""
        scene = self.trajectory.scene
        best = (middle, state.current, self._facing(unknown, middle, pose), 0.0)
        best_score = -1.0
        for point, facing in self._viewpoint_candidates(middle, cells, pose, unknown):
            if not np.isfinite(distance[point]):
                continue
            px, pz = self.grid.centre(*point)
            places = sorted(state.places, key=lambda entry: math.hypot(entry[1] - px, entry[2] - pz))
            anchor = next((entry[0] for entry in places
                           if g.segment_clear(standable, self.grid, entry[1:3], (px, pz))), None)
            if anchor is None:
                continue
            gain = self._view_gain(state, unknown, point, facing)
            turn = scene.turn_radius * abs(wrap(facing - pose.heading))
            score = gain / (scene.turn_radius + float(distance[point]) + turn)
            if score > best_score:
                best_score, best = score, (point, anchor, facing, gain)
        return best

    def _viewpoint_candidates(self, middle: tuple[int, int], cells: np.ndarray, pose: SimPose,
                              unknown: np.ndarray) -> Iterator[tuple[tuple[int, int], float]]:
        """Sample on the long axis of the edge and at standoffs from each sample."""
        scene = self.trajectory.scene
        major = int(np.argmax(np.ptp(cells, axis=0)))
        ordered = cells[np.argsort(cells[:, major], kind="stable")]
        first, last = ordered[len(ordered) // 4], ordered[3 * len(ordered) // 4]
        edges = dict.fromkeys((middle, (int(first[0]), int(first[1])), (int(last[0]), int(last[1]))))
        for edge in edges:
            wx, wz = self.grid.centre(*edge)
            facing = self._facing(unknown, edge, pose)
            for standoff in STANDOFFS:
                back = standoff * scene.full_speed
                point = self.grid.cell(wx - back * math.cos(facing), wz - back * math.sin(facing))
                yield point, facing

    def _view_gain(self, state: SlamState, unknown: np.ndarray, point: tuple[int, int], facing: float) -> float:
        """Estimate unseen cells in view, stopping hypothetical rays at observed obstacles."""
        key = point, facing
        rays = state.view_rays.get(key)
        if rays is None:
            px, pz = self.grid.centre(*point)
            floor, _ = g.visible(self.trajectory.scene, self.grid, state.observed == g.OCCUPIED,
                                 SimPose(0, px, pz, facing), VIEW_RANGE * self.trajectory.scene.full_speed)
            rays = np.flatnonzero(floor)
            if len(state.view_rays) >= VIEW_CACHE_SIZE:
                del state.view_rays[next(iter(state.view_rays))]
            state.view_rays[key] = rays
        return NATS_PER_CELL * int(unknown.ravel()[rays].sum())

    def _apply_recovery(self, state: SlamState, inputs: UnderstandingInputs) -> None:
        """Count a released approach or an escalated recovery once against its frontier."""
        mission = inputs.mission
        if mission is not None:
            previous, state.previous_target = state.previous_target, mission.target
            if previous is not None and mission.target is None and mission.phase in (
                "explore", "epistemic_probe", "loop_close",
            ):
                state.failed[previous] = state.failed.get(previous, 0) + 1
        outcome = inputs.recovery
        if outcome is None or outcome.blamed is None or outcome.status not in ("escalated", "stuck"):
            return
        episode = outcome.episode_id
        if episode in state.handled_episodes:
            return
        state.handled_episodes.add(episode)
        state.failed[outcome.blamed] = state.failed.get(outcome.blamed, 0) + 1
        if outcome.blacklist_until is not None:
            state.blacklist[outcome.blamed] = outcome.blacklist_until

    # Tier 2 --------------------------------------------------------------------

    def _envelope(self, observed: np.ndarray, pose: SimPose, tick: int
                  ) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
        """How far the disk can travel along each bearing before touching an obstacle or unknown space."""
        scene = self.trajectory.scene
        reach = VIEW_RANGE * scene.full_speed
        bearings = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
        headings = pose.heading - bearings
        directions = np.stack((np.cos(headings), np.sin(headings)), axis=1)
        normals = np.stack((-np.sin(headings), np.cos(headings)), axis=1)
        nearby = self._near(pose, reach + self.obstacle_radius)
        occupied = observed == g.OCCUPIED
        boundary = (observed == g.UNKNOWN) & g.within_radius(observed == g.FREE, 1.5 * self.grid.resolution)
        # The occupied pose rules out obstacle points inside its actual disk,
        # even where the grid square straddles the footprint and is unknown.
        boundary &= ~self._near(pose, scene.radius)
        to_obstacle, nearest = self._travel(np.argwhere(occupied & nearby), pose, directions, normals,
                                            self.obstacle_radius, reach)
        to_unknown, _ = self._travel(np.argwhere(boundary & nearby), pose, directions, normals,
                                     self.unknown_radius, reach)
        edge = self._to_edge(pose, directions, scene.radius, reach)
        to_unknown = np.minimum(to_unknown, edge)
        tau = np.minimum(to_obstacle, to_unknown)
        provenance = tuple("parallax_verified" if obstacle <= unknown else "abstain"
                           for obstacle, unknown in zip(to_obstacle, to_unknown, strict=True))
        thin = tuple(bool(cell is not None and self.thin[cell]) for cell in nearest)
        envelope = ClearanceEnvelope(
            bearings=tuple(float(value) for value in bearings),
            tau=tuple(scene.action_seconds(float(value)) for value in tau),
            sigma=(SIGMA,) * ENVELOPE_BEARINGS, provenance=provenance, thin_hazard=thin,
            zero_parallax=(False,) * ENVELOPE_BEARINGS,
        )
        # Request a small heading change where the near field interrupts a
        # survey. The reverse survey stays on a known centerline because the
        # camera cannot look into that motion. The envelope still abstains
        # where the flank of either motion has not been seen.
        needs = []
        for bearing in (0.0, math.pi):
            sector = np.cos(bearings - bearing) >= math.cos(math.pi / 12)
            room = np.minimum(to_obstacle, edge)[sector].min()
            gap = (to_unknown < to_obstacle) & (tau < 0.12 * scene.full_speed)
            if not (gap & sector).any() or room < 0.08 * scene.full_speed:
                continue
            if bearing != 0.0:
                back = 0.08 * scene.full_speed
                a = pose.x, pose.z
                b = pose.x - back * math.cos(pose.heading), pose.z - back * math.sin(pose.heading)
                if not g.segment_clear(observed == g.FREE, self.grid, a, b):
                    continue
            needs.append(EpistemicNeed("parallax_at", "rotational_sweep", bearing, NATS_PER_CELL,
                                       "moderate_speed", tick, 0.15))
        return envelope, tuple(needs)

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
            kinematics=Kinematics(
                1.0, 1.0, scene.curvature(-1.0), -scene.curvature(1.0), 0.0, lag, 1.0, turn_radius,
                steering_curve=tuple(scene.curvature(float(s)) for s in np.linspace(-1.0, 1.0, STEERING_SAMPLES)),
            ),
            cold_optics=False, unexcited_axes=(), needs=(),
        )

    def update(self, state, inputs: UnderstandingInputs, *, contacts):
        return state, self.calibration


@dataclass
class ContactState:
    next_frame: int = 1
    events: int = 0
    contacts: int = 0
    probes: int = 0
    travelled: float = 0.0  # action-seconds
    window: deque = field(default_factory=lambda: deque(maxlen=PROGRESS_WINDOW))  # (commanded, pose before)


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
        state.window.append((commanded, frames[state.next_frame - 1].pose))
        events = []
        for index, frame in enumerate(fresh, start=state.next_frame):
            if frame.contact and not frames[index - 1].contact:
                state.events += 1
                state.contacts += 1
                event = self._event(state.events, frame, inputs)
                events.append(event)
                state.probes += int(event.probe)
        state.next_frame = len(frames)
        window_commanded = sum(item[0] for item in state.window)
        start = state.window[0][1]
        end = frames[-1].pose
        achieved = scene.action_seconds(math.hypot(end.x - start.x, end.z - start.z))
        # A multi-point turn can change heading while hardly moving the centre.
        yaw = scene.action_seconds(scene.turn_radius) * abs(wrap(end.heading - start.heading))
        progress = Progress(PROGRESS_WINDOW, window_commanded, achieved,
                            stuck_suspected=window_commanded >= STUCK_COMMANDED
                            and max(achieved, yaw) < STUCK_RATIO * window_commanded)
        exposure = max(state.travelled, 1e-6)
        risk = RiskBudget(state.contacts / exposure, state.probes / exposure,
                          (state.contacts - state.probes) / exposure, rate_budget=0.02, eps_explore=0.02,
                          probe_allowance=0.25)
        return state, Contacts(tuple(events), progress, risk, freeze_until=inputs.frame_index)

    def _event(self, number: int, frame: TruthFrame, inputs: UnderstandingInputs) -> ContactEvent:
        bearing, severity = contact_bearing_and_severity(self.trajectory.scene, frame)
        need = None if inputs.mission is None else inputs.mission.serving
        probe = need is not None and abs(frame.throttle) <= need.max_closing_speed
        return ContactEvent(
            f"contact-{number}", inputs.frame_index, "confirmed", "probe_contact" if probe else "bump",
            bearing, severity, 1.0, None if inputs.mission is None else inputs.mission.target, probe=probe, duration=1,
        )


class OracleClearanceScale:
    """The oracle's sigma is already exact, so the conformal quantile stays at one."""

    def update(self, state, inputs: UnderstandingInputs, *, slam, contacts):
        return state, ClearanceScale(quantile=1.0, miscoverage=0.05)
