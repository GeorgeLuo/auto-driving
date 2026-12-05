"""Derive the place graph, clearance and sweep needs from observed floor cells.

An estimator owns pose and observation generation. The map consumes masks in
one fixed local frame and uses only accumulated observations for hypothetical
view gain, reachability and clearance. Grid, speed and body geometry must share
the same distance unit.
The published graph converts to place 0 and to action-time units.
"""

from __future__ import annotations

import math
from collections.abc import Iterable, Iterator
from dataclasses import dataclass, field, fields, replace

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    EpistemicNeed,
    Frontier,
    Place,
    PlaceGraph,
    Portal,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.shared.units import PoseCovariance

PLACE_SPACING = 0.3  # action-seconds between breadcrumb places
ENVELOPE_BEARINGS = 72
SIGMA = 0.01  # action-seconds of clearance uncertainty
MIN_FRONTIER_CELLS = 6
FRONTIER_MATCH = 0.18  # action-seconds
FACING_RADIUS = 0.225  # action-seconds
SEED_MARGIN = 0.09  # action-seconds
NATS_PER_CELL = math.log(2.0)  # an unseen cell is an even bet between free and occupied
SURVEY_RADIUS = 1.0  # action-seconds around a place its survey covers
SURVEY_SECTORS = 8
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
STANDOFFS = (0.0, 0.15, 0.3)  # candidate distances from the edge, in action-seconds
VIEW_CACHE_SIZE = 512


@dataclass(frozen=True)
class MapPose:
    """A pose in the grid frame. Positive heading turns from +x toward +z.

    The grid uses x forward and z right at heading zero. Pose covariance, when
    supplied, is already in the published place-0 frame and units.
    """

    x: float
    z: float
    heading: float
    covariance: PoseCovariance = (0.0,) * 9

    def relative_to(self, origin: MapPose, full_speed: float) -> tuple[float, float, float]:
        """Express this grid pose in the contract's counterclockwise action-time frame."""
        dx, dz = self.x - origin.x, self.z - origin.z
        forward = dx * math.cos(origin.heading) + dz * math.sin(origin.heading)
        left = dx * math.sin(origin.heading) - dz * math.cos(origin.heading)
        return forward / full_speed, left / full_speed, _wrap(origin.heading - self.heading)


@dataclass(frozen=True)
class MapEstimate:
    """The contract geometry that can be derived independently of pose registration."""

    graph: PlaceGraph
    envelope: ClearanceEnvelope
    needs: tuple[EpistemicNeed, ...]


def _wrap(angle: float) -> float:
    return math.remainder(angle, math.tau)


@dataclass(frozen=True, kw_only=True)
class MapHistory:
    """Retain frontier identities and approach outcomes independently of any raster."""
    places: dict[str, MapPose] = field(default_factory=dict)
    surveys: dict[str, tuple[float, ...]] = field(default_factory=dict)
    portals: dict[tuple[str, str], int] = field(default_factory=dict)  # traversals
    current: str = "place-0"
    closures: int = 0
    frontiers: list[tuple[str, float, float]] = field(default_factory=list)  # id, world target
    next_frontier: int = 1
    failed: dict[str, int] = field(default_factory=dict)
    blacklist: dict[str, int] = field(default_factory=dict)
    handled_episodes: set[str] = field(default_factory=set)
    last_abandonment: int = -1
    view_cache: tuple[g.GridView, np.ndarray, dict[tuple[tuple[int, int], float], tuple[np.ndarray, np.ndarray, np.ndarray]]] | None = None


@dataclass(frozen=True, eq=False)
class MapState(MapHistory):
    """Bundle accumulated masks with their mapper history for an incremental caller."""

    observed: np.ndarray
    footprint_clear: np.ndarray
    view_rays: dict[tuple[tuple[int, int], float], tuple[np.ndarray, np.ndarray, np.ndarray]] = field(default_factory=dict)

    def history(self) -> MapHistory:
        """Discard raster and sight caches once a raw-ray caller has used the result."""
        return MapHistory(**{item.name: getattr(self, item.name) for item in fields(MapHistory)})

    def working_copy(self) -> MapState:
        """Keep changes local until the mapper has produced the next estimate."""
        return replace(
            self, observed=self.observed.copy(), footprint_clear=self.footprint_clear.copy(),
            places=self.places.copy(), surveys=self.surveys.copy(), portals=self.portals.copy(),
            failed=self.failed.copy(), blacklist=self.blacklist.copy(),
            handled_episodes=self.handled_episodes.copy(), view_rays=self.view_rays.copy(),
        )


@dataclass(frozen=True, eq=False)
class RayMap:
    """Give the mapper an accumulated belief raster and optional graph anchors."""

    free: np.ndarray
    verified: np.ndarray
    prior_sigma: np.ndarray  # NaN where there is no prior boundary
    footprint_clear: np.ndarray
    places: dict[str, MapPose] | None  # None to derive breadcrumbs from the observed raster
    portals: dict[tuple[str, str], int]
    current: str
    last_safe: str
    zero_parallax: np.ndarray | None = None  # prior cells without observable parallax
    traversed_centres: np.ndarray | None = None  # cells containing actual contact-free poses
    prior_free: np.ndarray | None = None  # imaged floor without corroborating parallax
    wall_moat: np.ndarray | None = None  # unknown cells within a wall departure buffer
    verified_sigma: np.ndarray | None = None  # grid-unit uncertainty of verified walls


@dataclass(frozen=True, eq=False)
class _FrontierSearch:
    """Share the current reachability and sight masks across the viewpoint search."""

    standable: np.ndarray
    unknown: np.ndarray
    distance: np.ndarray
    traversed_centres: np.ndarray | None = None


@dataclass(frozen=True)
class _Viewpoint:
    """Keep a candidate's viewing direction and gain with its stand cell and graph anchor."""

    cell: tuple[int, int]
    anchor: str
    facing: float
    gain: float


class MapPipeline:
    """Turn free, occupied and certified footprint cells into traversable geometry."""

    def __init__(
        self, grid: g.FloorGrid, origin: MapPose, *,
        view: g.GridView, full_speed: float, radius: float, turn_radius: float,
        frontier_match: float | None = None, facing_radius: float | None = None,
        seed_margin: float | None = None,
    ) -> None:
        """Use grid-unit overrides when the caller supplies fixed map distances."""
        self.grid = grid
        self.origin = origin
        self.view = view
        self.full_speed = full_speed
        self.radius = radius
        self.turn_radius = turn_radius
        self.frontier_match = FRONTIER_MATCH * full_speed if frontier_match is None else frontier_match
        self.facing_radius = FACING_RADIUS * full_speed if facing_radius is None else facing_radius
        self.seed_margin = SEED_MARGIN * full_speed if seed_margin is None else seed_margin
        # Inflating obstacles along both local box axes also covers rotated corners.
        self.obstacle_radius = math.sqrt(2) * radius + grid.resolution * math.sqrt(0.5)
        self.centres = grid.centres()

    def certified_footprint(self, poses: Iterable[MapPose]) -> np.ndarray:
        """Certify cells fully inside a footprint at a caller-verified pose."""
        cells = np.zeros(self.grid.shape, bool)
        xs, zs = self.centres
        half = self.grid.resolution / 2
        for pose in poses:
            cells |= np.hypot(abs(xs - pose.x) + half, abs(zs - pose.z) + half) <= self.radius
        return cells

    def update(
        self, state: MapState | None, pose: MapPose, inputs: UnderstandingInputs, *,
        free: np.ndarray, occupied: np.ndarray, footprint_clear: np.ndarray,
    ) -> tuple[MapState, MapEstimate]:
        """Accumulate boolean cell masks; occupied evidence wins over footprint and floor."""
        for mask in (free, occupied, footprint_clear):
            if mask.shape != self.grid.shape or mask.dtype != np.bool_:
                raise ValueError("map observations must be boolean masks shaped like the floor grid")
        if state is None:
            state = MapState(np.full(self.grid.shape, g.UNKNOWN, np.int8), np.zeros(self.grid.shape, bool))
        else:
            state = state.working_copy()
        self._observe(state, free, occupied, footprint_clear)
        return self._derive(state, pose, inputs)

    def update_rays(
        self, history: MapHistory, pose: MapPose, inputs: UnderstandingInputs, rays: RayMap, *, graph_only: bool = False,
    ) -> tuple[MapHistory, MapEstimate]:
        """Replace the old raster using raw rays at their current Place poses."""
        observed = np.full(self.grid.shape, g.UNKNOWN, np.int8)
        observed[rays.free] = g.FREE
        unverified_floor = None
        if rays.prior_free is not None:
            observed[rays.prior_free] = g.FREE
            unverified_floor = rays.prior_free & ~(rays.free | rays.footprint_clear)
        occupied = rays.verified | np.isfinite(rays.prior_sigma)
        observed[occupied] = g.OCCUPIED
        metadata = {item.name: getattr(history, item.name) for item in fields(MapHistory)}
        view_rays: dict[tuple[tuple[int, int], float], tuple[np.ndarray, np.ndarray, np.ndarray]] = {}
        if isinstance(history, MapState) and np.array_equal(history.observed == g.OCCUPIED, occupied):
            view_rays = history.view_rays
        elif history.view_cache is not None and _same_view(history.view_cache[0], self.view):
            prev_occ = history.view_cache[1]
            if np.array_equal(prev_occ, occupied):
                view_rays = history.view_cache[2]
            else:
                added_flat = (occupied & ~prev_occ).ravel()
                removed_flat = (prev_occ & ~occupied).ravel()
                has_added = bool(added_flat.any())
                has_removed = bool(removed_flat.any())
                view_rays = {
                    k: entry for k, entry in history.view_cache[2].items()
                    if (not has_added or (not added_flat[entry[0]].any() and not added_flat[entry[1]].any()))
                    and (not has_removed or not removed_flat[entry[2]].any())
                }
        state = MapState(observed, rays.footprint_clear, **metadata, view_rays=view_rays).working_copy()
        if rays.places is not None:
            state = replace(state, places=rays.places, portals=rays.portals, current=rays.current)
        state, estimate = self._derive(state, pose, inputs, rays=rays, unverified_floor=unverified_floor, graph_only=graph_only)
        if rays.places is None:
            return state, estimate
        # Approach counters for retired identities can no longer affect the graph.
        active = {item[0] for item in state.frontiers}
        return replace(
            state.history(),
            failed={key: value for key, value in state.failed.items() if key in active},
            blacklist={key: value for key, value in state.blacklist.items() if key in active},
            view_cache=(self.view, occupied, state.view_rays),
        ), estimate

    def _derive(
        self, state: MapState, pose: MapPose, inputs: UnderstandingInputs, *, rays: RayMap | None = None,
        unverified_floor: np.ndarray | None = None, graph_only: bool = False,
    ) -> tuple[MapState, MapEstimate]:
        state = self._count_failed_approaches(state, inputs)
        supported = np.where((state.observed == g.UNKNOWN) & state.footprint_clear, g.FREE, state.observed)
        search, maybe = self._frontier_search(
            supported, pose, traversed=None if rays is None else rays.traversed_centres,
            moat=None if rays is None else rays.wall_moat,
        )
        anchored = rays is None or rays.places is None
        if anchored:
            state = self._anchor_places(state, pose, search.standable)
        else:
            state.surveys[state.current] = self._survey(state, state.current)
        if state.portals:
            xs = [state.places[name].x for pair in state.portals for name in pair]
            zs = [state.places[name].z for pair in state.portals for name in pair]
            lo = self.grid.cell(min(xs) - self.full_speed, min(zs) - self.full_speed)
            hi = self.grid.cell(max(xs) + self.full_speed, max(zs) + self.full_speed)
            sub_space = cv2.distanceTransform(
                (state.observed[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1] != g.OCCUPIED).astype(np.uint8), cv2.DIST_L2, 5,
            )
            space = np.zeros(self.grid.shape, np.float32)
            space[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1] = sub_space
        else:
            space = np.empty(0, np.float32)
        state, frontiers = self._frontiers(state, maybe, pose, search)
        graph = PlaceGraph(
            places=tuple(self._place(state, place_id) for place_id in state.places),
            portals=tuple(self._portal(state, space, pair, count) for pair, count in state.portals.items()),
            frontiers=frontiers,
            current_place=state.current, last_safe_place=state.current if anchored else rays.last_safe,
            accepted_closures=state.closures,
        )
        if graph_only:
            return state, MapEstimate(graph, ClearanceEnvelope(), ())
        envelope, needs = (self._envelope(supported, pose, inputs.frame_index) if rays is None else
                           self._ray_envelope(supported, pose, inputs.frame_index, rays, unverified_floor))
        return state, MapEstimate(graph, envelope, needs)

    @staticmethod
    def _observe(state: MapState, free: np.ndarray, occupied: np.ndarray, footprint_clear: np.ndarray) -> None:
        np.logical_or(state.footprint_clear, footprint_clear, out=state.footprint_clear)
        observed = state.observed
        if (occupied & (observed != g.OCCUPIED)).any():
            state.view_rays.clear()
        observed[free & (observed != g.OCCUPIED)] = g.FREE
        observed[occupied] = g.OCCUPIED

    def _frontier_search(
        self, observed: np.ndarray, pose: MapPose, *, traversed: np.ndarray | None, moat: np.ndarray | None,
    ) -> tuple[_FrontierSearch, np.ndarray]:
        blocked = g.within_radius(observed == g.OCCUPIED, self.obstacle_radius, self.grid.resolution)
        unknown = g.within_radius(observed == g.UNKNOWN, self.radius, self.grid.resolution)
        base = ~blocked & ~unknown
        known = ~unknown if traversed is None else (~unknown | traversed)
        frontier_unknown = unknown if moat is None else g.within_radius(
            (observed == g.UNKNOWN) & ~moat, self.radius, self.grid.resolution,
        )
        standable = ~blocked & known
        maybe = ~blocked & frontier_unknown & ~known
        distance = g.wavefront(standable, self._seed(base, pose), self.grid.resolution)
        isolated = traversed if not np.isfinite(distance[base]).any() else None
        return _FrontierSearch(standable, observed == g.UNKNOWN, distance, isolated), maybe

    def _footprint(
        self, observed: np.ndarray, traversed: np.ndarray | None = None, *, wall_moat: np.ndarray | None = None,
    ) -> tuple[np.ndarray, np.ndarray]:
        """Cells where the disk is known to fit, and cells where it might once more is seen."""
        blocked = g.within_radius(observed == g.OCCUPIED, self.obstacle_radius, self.grid.resolution)
        unknown = g.within_radius(observed == g.UNKNOWN, self.radius, self.grid.resolution)
        # An actually occupied centre also certifies a stance. It does not
        # classify any of the adjacent unknown cells as floor.
        known = ~unknown if traversed is None else (~unknown | traversed)
        frontier_unknown = unknown if wall_moat is None else g.within_radius(
            (observed == g.UNKNOWN) & ~wall_moat, self.radius, self.grid.resolution,
        )
        return ~blocked & known, ~blocked & frontier_unknown & ~known

    def _seed(self, standable: np.ndarray, pose: MapPose) -> tuple[int, int]:
        """The body's cell, or the nearest standable cell when the body grazes an obstacle."""
        cell = self.grid.cell(pose.x, pose.z)
        if standable[cell]:
            return cell
        candidates = np.argwhere(standable & self._near(pose, 4 * self.radius + self.seed_margin))
        if not len(candidates):
            return cell
        nearest = np.argmin(np.hypot(candidates[:, 0] - cell[0], candidates[:, 1] - cell[1]))
        return int(candidates[nearest, 0]), int(candidates[nearest, 1])

    def _anchor_places(self, state: MapState, pose: MapPose, standable: np.ndarray) -> MapState:
        if not state.places:
            state.places["place-0"] = self.origin
        nearest = min(state.places, key=lambda name: math.hypot(pose.x - state.places[name].x,
                                                                pose.z - state.places[name].z))
        anchor = state.places[nearest]
        if math.hypot(pose.x - anchor.x, pose.z - anchor.z) > PLACE_SPACING * self.full_speed:
            place_id = f"place-{len(state.places)}"
            state.places[place_id] = pose
            self._link(state, state.current, place_id)
            state = replace(state, current=place_id)
        elif nearest != state.current and g.segment_clear(standable, self.grid, (pose.x, pose.z), (anchor.x, anchor.z)):
            pair = tuple(sorted((state.current, nearest)))
            if pair not in state.portals:
                current = state.places[state.current]
                if not g.segment_clear(standable, self.grid, (current.x, current.z), (anchor.x, anchor.z)):
                    return state
                state = replace(state, closures=state.closures + 1)
            self._link(state, state.current, nearest)
            state = replace(state, current=nearest)
        state.surveys[state.current] = self._survey(state, state.current)
        return state

    @staticmethod
    def _link(state: MapState, a: str, b: str) -> None:
        pair = (a, b) if a < b else (b, a)
        state.portals[pair] = state.portals.get(pair, 0) + 1

    def _survey(self, state: MapState, place_id: str) -> tuple[float, ...]:
        place = state.places[place_id]
        radius = SURVEY_RADIUS * self.full_speed
        pad = 2 * self.grid.resolution
        lo = self.grid.cell(place.x - radius - pad, place.z - radius - pad)
        hi = self.grid.cell(place.x + radius + pad, place.z + radius + pad)
        xs, zs = self.centres
        dx = xs[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1] - place.x
        dz = zs[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1] - place.z
        within = np.hypot(dx, dz) <= radius
        bearing = np.mod(place.heading - np.arctan2(dz[within], dx[within]), math.tau)  # counterclockwise from the place's heading
        sector = np.minimum((bearing / math.tau * SURVEY_SECTORS).astype(int), SURVEY_SECTORS - 1)
        seen = (state.observed[lo[0]:hi[0] + 1, lo[1]:hi[1] + 1] != g.UNKNOWN)[within]
        totals = np.bincount(sector, minlength=SURVEY_SECTORS)
        known = np.bincount(sector[seen], minlength=SURVEY_SECTORS)
        return tuple(float(k / t) if t else 1.0 for k, t in zip(known, totals, strict=True))

    def _place(self, state: MapState, place_id: str) -> Place:
        pose = state.places[place_id]
        x, z, heading = pose.relative_to(self.origin, self.full_speed)
        return Place(place_id, x, z, heading, pose.covariance, state.surveys.get(place_id, (0.0,) * SURVEY_SECTORS),
                     is_origin=place_id == "place-0")

    def _portal(self, state: MapState, space: np.ndarray, pair: tuple[str, str], traversals: int) -> Portal:
        """A traversed link is twice as wide as its smallest gap to a seen obstacle."""
        a, b = (state.places[name] for name in pair)
        steps = np.linspace(0.0, 1.0, 16)
        i, j, _ = self.grid.cells(a.x + (b.x - a.x) * steps, a.z + (b.z - a.z) * steps)
        width = 2.0 * float(space[i, j].min()) * self.grid.resolution
        bearing = _wrap(a.heading - math.atan2(b.z - a.z, b.x - a.x))
        return Portal(
            f"portal:{pair[0]}:{pair[1]}", pair, width / self.turn_radius, 0.0, bearing, 1.0, traversals, 0, 0,
            blocked_belief=0.0, blacklist_until=0,
        )

    def _frontiers(
        self, state: MapState, maybe: np.ndarray, pose: MapPose, search: _FrontierSearch,
    ) -> tuple[MapState, tuple[Frontier, ...]]:
        """Standable cells bordering ones the disk might reach once seen, grouped and tracked by identity.

        The middle of the edge gives the cluster a stable identity. Viewpoints
        sample along that edge and stand back where the camera can see past it.
        Reach includes the path to the viewpoint and the turn to face it.
        """
        edge = search.standable & g.within_radius(maybe, 1.5 * self.grid.resolution, self.grid.resolution)
        found: list[tuple[str, float, float]] = []
        frontiers = []
        unmatched = list(state.frontiers)
        minimum = MIN_FRONTIER_CELLS if search.traversed_centres is None else 1
        standable_places = [
            (name, place) for name, place in state.places.items()
            if search.standable[self.grid.cell(place.x, place.z)]
        ]
        for cells in g.clusters(edge, min_cells=minimum):
            if len(cells) < MIN_FRONTIER_CELLS and not search.traversed_centres[tuple(cells.T)].any():
                continue
            cell = _edge_middle(cells, search.distance)
            wx, wz = self.grid.centre(*cell)
            state, frontier_id = self._identity(state, unmatched, wx, wz)
            found.append((frontier_id, wx, wz))
            viewpoint = self._viewpoint(state, cell, cells, pose, search=search, standable_places=standable_places)
            frontiers.append(self._frontier(state, pose, frontier_id, viewpoint, cell=cell, distance=search.distance))
        return replace(state, frontiers=found), tuple(frontiers)

    def _frontier(
        self, state: MapState, pose: MapPose, frontier_id: str, view: _Viewpoint, *,
        cell: tuple[int, int], distance: np.ndarray,
    ) -> Frontier:
        failures = state.failed.get(frontier_id, 0)
        status = ("unreachable" if not np.isfinite(distance[cell]) else
                  "unresolved" if failures >= UNRESOLVED_AFTER else "open")
        target = MapPose(*self.grid.centre(*view.cell), view.facing)
        x, z, facing = target.relative_to(self.origin, self.full_speed)
        path = float(distance[view.cell]) if np.isfinite(distance[view.cell]) else float(distance[cell])
        approach = pose.heading if path <= self.turn_radius else math.atan2(target.z - pose.z, target.x - pose.x)
        turn = self.turn_radius * abs(_wrap(view.facing - approach))
        return Frontier(
            frontier_id, view.anchor, x, z, facing, "open_sector", view.gain,
            (path + turn) / self.full_speed if status != "unreachable" else math.inf, 0.0, status, failures,
            state.blacklist.get(frontier_id, 0),
        )

    def _facing(self, unknown: np.ndarray, cell: tuple[int, int], pose: MapPose) -> float:
        """The world heading from ``cell`` toward the unseen cells around it."""
        half = int(self.facing_radius / self.grid.resolution)
        nx, nz = self.grid.shape
        i0, j0 = max(cell[0] - half, 0), max(cell[1] - half, 0)
        window = np.argwhere(unknown[i0:min(cell[0] + half + 1, nx), j0:min(cell[1] + half + 1, nz)])
        wx, wz = self.grid.centre(*cell)
        if not len(window):
            return math.atan2(wz - pose.z, wx - pose.x)
        ux, uz = self.grid.centre(int(window[:, 0].mean()) + i0, int(window[:, 1].mean()) + j0)
        return math.atan2(uz - wz, ux - wx)

    def _identity(self, state: MapState, unmatched: list[tuple[str, float, float]], wx: float, wz: float
                  ) -> tuple[MapState, str]:
        best = min(unmatched, key=lambda entry: math.hypot(entry[1] - wx, entry[2] - wz), default=None)
        if best is not None and math.hypot(best[1] - wx, best[2] - wz) <= self.frontier_match:
            unmatched.remove(best)
            return state, best[0]
        return replace(state, next_frontier=state.next_frontier + 1), f"frontier-{state.next_frontier}"

    def _viewpoint(
        self, state: MapState, middle: tuple[int, int], cells: np.ndarray, pose: MapPose, *, search: _FrontierSearch,
        standable_places: list[tuple[str, MapPose]] | None = None,
    ) -> _Viewpoint:
        """Choose a view of the edge that pays for its approach with new information."""
        best = _Viewpoint(middle, state.current, self._facing(search.unknown, middle, pose), 0.0)
        best_score = -1.0
        place_items = list(state.places.items()) if standable_places is None else standable_places
        for point, facing in self._viewpoint_candidates(middle, cells, pose, search.unknown):
            if not np.isfinite(search.distance[point]):
                continue
            gain = self._view_gain(state, search.unknown, point, facing)
            turn = self.turn_radius * abs(_wrap(facing - pose.heading))
            score = gain / (self.turn_radius + float(search.distance[point]) + turn)
            if score <= best_score:
                continue
            px, pz = self.grid.centre(*point)
            places = sorted(place_items, key=lambda entry: math.hypot(entry[1].x - px, entry[1].z - pz))
            anchor = next((name for name, place in places
                           if g.segment_clear(search.standable, self.grid, (place.x, place.z), (px, pz))), None)
            if anchor is None:
                continue
            best_score, best = score, _Viewpoint(point, anchor, facing, gain)
        return best

    def _viewpoint_candidates(self, middle: tuple[int, int], cells: np.ndarray, pose: MapPose,
                              unknown: np.ndarray) -> Iterator[tuple[tuple[int, int], float]]:
        """Sample on the long axis of the edge and at standoffs from each sample."""
        major = int(np.argmax(np.ptp(cells, axis=0)))
        ordered = cells[np.argsort(cells[:, major], kind="stable")]
        first, last = ordered[len(ordered) // 4], ordered[3 * len(ordered) // 4]
        edges = dict.fromkeys((middle, (int(first[0]), int(first[1])), (int(last[0]), int(last[1]))))
        for edge in edges:
            wx, wz = self.grid.centre(*edge)
            facing = self._facing(unknown, edge, pose)
            for standoff in STANDOFFS:
                back = standoff * self.full_speed
                point = self.grid.cell(wx - back * math.cos(facing), wz - back * math.sin(facing))
                yield point, facing

    def _view_gain(self, state: MapState, unknown: np.ndarray, point: tuple[int, int], facing: float) -> float:
        """Estimate unseen cells in view, stopping hypothetical rays at observed obstacles."""
        step = self.view.facing_step
        key = point, facing if step is None else round(facing / step) * step
        entry = state.view_rays.get(key)
        if entry is None:
            px, pz = self.grid.centre(*point)
            entry = g.visible_floor_trace(self.grid, state.observed == g.OCCUPIED, self.view, x=px, z=pz, heading=facing)
            if len(state.view_rays) >= VIEW_CACHE_SIZE:
                del state.view_rays[next(iter(state.view_rays))]
            state.view_rays[key] = entry
        return NATS_PER_CELL * int(unknown.ravel()[entry[0]].sum())

    def _count_failed_approaches(self, state: MapState, inputs: UnderstandingInputs) -> MapState:
        """Count each mission abandonment and recovery escalation once against its frontier."""
        mission = inputs.mission
        if mission is not None and mission.abandoned is not None:
            if mission.frame_index > state.last_abandonment:
                state = replace(state, last_abandonment=mission.frame_index)
                state.failed[mission.abandoned] = state.failed.get(mission.abandoned, 0) + 1
        outcome = inputs.recovery
        if outcome is None or outcome.blamed is None:
            return state
        episode = outcome.episode_id
        if episode in state.handled_episodes or outcome.status not in ("escalated", "stuck"):
            return state
        state.handled_episodes.add(episode)
        state.failed[outcome.blamed] = state.failed.get(outcome.blamed, 0) + 1
        if outcome.blacklist_until is not None:
            state.blacklist[outcome.blamed] = outcome.blacklist_until
        return state

    def _envelope(self, observed: np.ndarray, pose: MapPose, tick: int
                  ) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
        """How far the disk can travel along each bearing before touching an obstacle or unknown space."""
        bearings = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
        to_obstacle, to_unknown = self._clearance_limits(observed, pose, bearings)
        tau = np.minimum(to_obstacle, to_unknown)
        provenance = tuple("parallax_verified" if obstacle <= unknown else "abstain"
                           for obstacle, unknown in zip(to_obstacle, to_unknown, strict=True))
        envelope = ClearanceEnvelope(
            bearings=tuple(float(value) for value in bearings),
            tau=tuple(float(value) / self.full_speed for value in tau),
            sigma=(SIGMA,) * ENVELOPE_BEARINGS, provenance=provenance, thin_hazard=(False,) * ENVELOPE_BEARINGS,
            zero_parallax=(False,) * ENVELOPE_BEARINGS,
        )
        near_gap = (to_unknown < to_obstacle) & (tau < 0.12 * self.full_speed)
        return envelope, self._sweep_needs(observed, pose, tick, bearings, to_obstacle=to_obstacle, gap=near_gap)

    def _ray_envelope(
        self, observed: np.ndarray, pose: MapPose, tick: int, rays: RayMap, unverified_floor: np.ndarray | None,
    ) -> tuple[ClearanceEnvelope, tuple[EpistemicNeed, ...]]:
        bearings = np.linspace(-math.pi, math.pi, ENVELOPE_BEARINGS, endpoint=False)
        to_verified, effective_unknown, to_prior, prior_sigmas, prior_zero = self._ray_limits(
            observed, pose, bearings, rays, unverified_floor,
        )
        obstacle = np.minimum(to_verified, to_prior)
        tau = np.minimum(obstacle, effective_unknown)
        verified = (to_verified == tau) & (tau < self.view.far)
        if rays.places is None and unverified_floor is None:
            # With no parallax handicap, keep the reference oracle's range-cap provenance.
            verified = to_verified == tau
        prior_only = ~verified & (to_prior == tau) & (tau < self.view.far)
        crosses_unverified = self._crosses_unverified(unverified_floor, pose, bearings, tau)
        unknown_limited = (effective_unknown < obstacle) & (effective_unknown < self.view.far)
        prior_limited = ~verified & ~unknown_limited & (prior_only | (crosses_unverified & (tau < self.view.far)))
        sigma = self._verified_sigmas(pose, bearings, rays.verified_sigma, verified)
        envelope = ClearanceEnvelope(
            bearings=tuple(map(float, bearings)), tau=tuple(map(float, tau / self.full_speed)),
            sigma=tuple(map(float, np.where(prior_only, prior_sigmas, sigma))),
            provenance=tuple(np.where(verified, "parallax_verified", np.where(
                prior_limited, "prior_only", "abstain",
            ))),
            thin_hazard=(False,) * len(bearings),
            zero_parallax=tuple(map(bool, (prior_only & prior_zero) | crosses_unverified)),
        )
        return envelope, self._sweep_needs(observed, pose, tick, bearings, to_obstacle=obstacle,
                                           gap=unknown_limited & (tau < 0.12 * self.full_speed))

    def _ray_limits(
        self, observed: np.ndarray, pose: MapPose, bearings: np.ndarray, rays: RayMap, floor: np.ndarray | None,
    ) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
        # A fully certified footprint can end inside the physical disk.
        # Include the adjacent unknown cells even on a ray map with no parallax handicap.
        verified, unknown = self._clearance_limits(
            observed, pose, bearings, prior=np.isfinite(rays.prior_sigma), cold_near_field=True,
        )
        prior, sigma, zero = self._prior_limits(pose, bearings, rays.prior_sigma, rays.zero_parallax)
        if rays.places is not None:
            unknown = self._without_wall_moat(
                unknown, prior, sigma, imaged=self._crosses_unverified(floor, pose, bearings, unknown),
            )
        return verified, unknown, prior, sigma, zero

    def _verified_sigmas(
        self, pose: MapPose, bearings: np.ndarray, cells: np.ndarray | None, verified: np.ndarray,
    ) -> np.ndarray:
        if cells is None:
            return np.full(len(bearings), SIGMA)
        wall, sigma, _ = self._prior_limits(pose, bearings, cells, None)
        return np.where(verified & (wall < self.view.far), sigma, SIGMA)

    def _without_wall_moat(
        self, unknown: np.ndarray, wall: np.ndarray, sigma: np.ndarray, *, imaged: np.ndarray,
    ) -> np.ndarray:
        """Attribute a wall buffer to the wall once the bearing reaches imaged floor."""
        moat = ((wall < self.view.far) & (unknown < wall) & imaged
                & (unknown >= wall - 2 * sigma * self.full_speed - self.obstacle_radius))
        return np.where(moat, self.view.far, unknown)

    def _crosses_unverified(
        self, floor: np.ndarray | None, pose: MapPose, bearings: np.ndarray, tau: np.ndarray,
    ) -> np.ndarray:
        """Flag imaged floor whose support will be used by the moving footprint."""
        if floor is None or not floor.any():
            return np.zeros(len(bearings), bool)
        step = self.grid.resolution / 2
        ranges = np.minimum(np.arange(1, math.ceil(self.view.far / step) + 1) * step, tau[:, None])
        directions, _ = self._directions(pose, bearings)
        i, j, inside = self.grid.cells(pose.x + directions[:, 0, None] * ranges,
                                       pose.z + directions[:, 1, None] * ranges)
        return (inside & (ranges > 0) & floor[i, j]).any(axis=1)

    def _prior_limits(
        self, pose: MapPose, bearings: np.ndarray, prior_sigma: np.ndarray, zero_parallax: np.ndarray | None,
    ) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        directions, normals = self._directions(pose, bearings)
        nearby = self._near(pose, self.view.far + self.obstacle_radius)
        cells = np.argwhere(np.isfinite(prior_sigma) & nearby)
        to_prior, limiting = self._travel_with_indices(cells, pose, directions, normals, radius=self.obstacle_radius)
        if not len(cells):
            return to_prior, np.full(len(bearings), SIGMA), np.zeros(len(bearings), bool)
        i, j = cells[limiting].T
        prior_zero = np.ones(len(bearings), bool) if zero_parallax is None else zero_parallax[i, j]
        return to_prior, prior_sigma[i, j].astype(float) / self.full_speed, prior_zero

    @staticmethod
    def _directions(pose: MapPose, bearings: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
        headings = pose.heading - bearings
        return (np.stack((np.cos(headings), np.sin(headings)), axis=1),
                np.stack((-np.sin(headings), np.cos(headings)), axis=1))

    def _clearance_limits(
        self, observed: np.ndarray, pose: MapPose, bearings: np.ndarray, *, prior: np.ndarray | None = None,
        cold_near_field: bool = False,
    ) -> tuple[np.ndarray, np.ndarray]:
        directions, normals = self._directions(pose, bearings)
        nearby = self._near(pose, self.view.far + self.obstacle_radius)
        occupied = observed == g.OCCUPIED
        if prior is not None:
            occupied &= ~prior
        near_floor = g.within_radius(observed == g.FREE, 1.5 * self.grid.resolution, self.grid.resolution)
        if cold_near_field:
            # Full-cell footprint evidence can end inside the physical disk.
            # Still sample unseen cells just outside the body on a cold map.
            near_floor |= self._near(pose, self.radius + 2 * self.grid.resolution)
        boundary = (observed == g.UNKNOWN) & near_floor
        # The occupied pose rules out obstacle points inside its actual disk,
        # even where the grid square straddles the footprint and is unknown.
        boundary &= ~self._near(pose, self.radius)
        to_obstacle = self._travel(np.argwhere(occupied & nearby), pose, directions, normals,
                                   radius=self.obstacle_radius)
        to_unknown = self._travel(np.argwhere(boundary & nearby), pose, directions, normals,
                                  radius=self.radius)
        return to_obstacle, to_unknown

    def _sweep_needs(
        self, observed: np.ndarray, pose: MapPose, tick: int, bearings: np.ndarray, *,
        to_obstacle: np.ndarray, gap: np.ndarray,
    ) -> tuple[EpistemicNeed, ...]:
        """Request a sweep for a near-field gap, with a known centreline for reverse."""
        needs = []
        for bearing in (0.0, math.pi):
            sector = np.cos(bearings - bearing) >= math.cos(math.pi / 12)
            room = to_obstacle[sector].min()
            if not (gap & sector).any() or room < 0.08 * self.full_speed:
                continue
            if bearing != 0.0:
                back = 0.08 * self.full_speed
                a = pose.x, pose.z
                b = pose.x - back * math.cos(pose.heading), pose.z - back * math.sin(pose.heading)
                if not g.segment_clear(observed == g.FREE, self.grid, a, b):
                    continue
            needs.append(EpistemicNeed("parallax_at", "rotational_sweep", bearing, NATS_PER_CELL,
                                       "moderate_speed", tick, 0.15))
        return tuple(needs)

    def _travel(self, cells: np.ndarray, pose: MapPose, directions: np.ndarray, normals: np.ndarray,
                *, radius: float) -> np.ndarray:
        return self._travel_with_indices(cells, pose, directions, normals, radius=radius)[0]

    def _travel_with_indices(
        self, cells: np.ndarray, pose: MapPose, directions: np.ndarray, normals: np.ndarray, *, radius: float,
    ) -> tuple[np.ndarray, np.ndarray]:
        reach = self.view.far
        if not len(cells):
            return np.full(len(directions), reach), np.zeros(len(directions), dtype=int)
        xs, zs = self.centres
        offsets = np.stack((xs[cells[:, 0], cells[:, 1]] - pose.x, zs[cells[:, 0], cells[:, 1]] - pose.z), axis=1)
        along = offsets @ directions.T
        across = offsets @ normals.T
        touching = (np.abs(across) < radius) & (along > 0)
        travel = np.where(touching, along - np.sqrt(np.maximum(radius ** 2 - across ** 2, 0.0)), np.inf)
        return np.clip(travel.min(axis=0), 0.0, reach), np.argmin(travel, axis=0)

    def _near(self, pose: MapPose, radius: float) -> np.ndarray:
        xs, zs = self.centres
        return np.hypot(xs - pose.x, zs - pose.z) <= radius


def _same_view(a: g.GridView, b: g.GridView) -> bool:
    return (a.far == b.far
            and a.rays_per_degree == b.rays_per_degree
            and a.range_step_cells == b.range_step_cells
            and a.facing_step == b.facing_step
            and abs(a.horizontal_fov - b.horizontal_fov) <= 1e-4
            and abs(a.near - b.near) <= 1e-4)


def _edge_middle(cells: np.ndarray, distance: np.ndarray) -> tuple[int, int]:
    """Prefer a reachable edge cell near the centre to give each frontier a stable identity."""
    reachable = np.isfinite(distance[cells[:, 0], cells[:, 1]])
    centre = cells.mean(axis=0)
    offset = np.hypot(cells[:, 0] - centre[0], cells[:, 1] - centre[1])
    index = int(np.argmin(np.where(reachable, offset, np.inf) if reachable.any() else offset))
    return int(cells[index, 0]), int(cells[index, 1])
