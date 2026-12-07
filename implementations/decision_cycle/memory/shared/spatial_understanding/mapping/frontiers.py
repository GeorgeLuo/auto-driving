"""Frontiers: standable floor bordering space the disk might reach once it is seen.

Detection groups the edge cells, identity carries a frontier from one raster to the next, a viewpoint chooses where
to look from and what that view is worth, and failed approaches are counted against the frontier they were for.
"""

from __future__ import annotations

import math
from collections.abc import Iterator
from dataclasses import dataclass, replace

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.state import (
    NATS_PER_CELL,
    MapPose,
    MapState,
    wrap,
)

MIN_FRONTIER_CELLS = 6  # cells to found a frontier
KEEP_FRONTIER_CELLS = 2  # cells a tracked frontier keeps its identity down to, while a view of it still gains
FRONTIER_MATCH = 0.18  # action-seconds
FACING_RADIUS = 0.225  # action-seconds
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
STANDOFFS = (0.15, 0.35, 0.55)  # candidate distances from the edge, in action-seconds
GAIN_RANGE = 1.25  # action-seconds: a view gains only the unseen cells it could confirm, within this range
BAN_DISTANCE = 0.10  # action-seconds: a failed view bans candidates this close (under the 0.20 standoff spacing)
BAN_TURN = 0.35  # radians: and facing this close (under the fov/3 facing spacing)
VIEW_CACHE_SIZE = 512


@dataclass(frozen=True, eq=False)
class FrontierSearch:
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


class FrontierTracker:
    """Find, identify, value and retire frontiers on one raster, carrying identities in the map state."""

    def __init__(
        self, grid: g.FloorGrid, origin: MapPose, view: g.GridView, *, full_speed: float, turn_radius: float,
        frontier_match: float | None = None, facing_radius: float | None = None,
    ) -> None:
        """Use grid-unit overrides when the caller supplies fixed map distances."""
        self.grid = grid
        self.origin = origin
        self.view = view
        self.full_speed = full_speed
        self.turn_radius = turn_radius
        self.frontier_match = FRONTIER_MATCH * full_speed if frontier_match is None else frontier_match
        self.facing_radius = FACING_RADIUS * full_speed if facing_radius is None else facing_radius
        self.gain_view = replace(view, far=min(view.far, GAIN_RANGE * full_speed))

    def detect(
        self, state: MapState, maybe: np.ndarray, pose: MapPose, search: FrontierSearch,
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
        minimum = KEEP_FRONTIER_CELLS if search.traversed_centres is None else 1
        standable_places = [
            (name, place) for name, place in state.places.items()
            if search.standable[self.grid.cell(place.x, place.z)]
        ]
        for cells in g.clusters(edge, min_cells=minimum):
            cell = _edge_middle(cells, search.distance)
            wx, wz = self.grid.centre(*cell)
            founding = len(cells) >= MIN_FRONTIER_CELLS or (
                search.traversed_centres is not None and search.traversed_centres[tuple(cells.T)].any())
            tracked = self._match(unmatched, wx, wz)
            if not founding and tracked is None:
                continue
            failed = () if tracked is None else state.failed_views.get(tracked, ())
            viewpoint = self._viewpoint(state, cell, cells, pose, search=search, standable_places=standable_places,
                                        failed=failed)
            if not founding and (viewpoint.gain <= 0 or not np.isfinite(search.distance[cell])):
                continue  # a shrunken frontier keeps its identity only while it can still be seen into and reached
            state, frontier_id = self._identity(state, unmatched, wx, wz)
            found.append((frontier_id, wx, wz))
            state.views[frontier_id] = (*self.grid.centre(*viewpoint.cell), viewpoint.facing)
            frontiers.append(self._frontier(state, pose, frontier_id, viewpoint, cell=cell, distance=search.distance))
        return replace(state, frontiers=found), tuple(frontiers)

    def _frontier(
        self, state: MapState, pose: MapPose, frontier_id: str, view: _Viewpoint, *,
        cell: tuple[int, int], distance: np.ndarray,
    ) -> Frontier:
        failures = state.failed.get(frontier_id, 0)
        # An open frontier must promise something: one no reachable view gains from is set aside, not chased.
        status = ("unreachable" if not np.isfinite(distance[cell]) else
                  "unresolved" if failures >= UNRESOLVED_AFTER or view.gain <= 0 else "open")
        target = MapPose(*self.grid.centre(*view.cell), view.facing)
        x, z, facing = target.relative_to(self.origin, self.full_speed)
        path = float(distance[view.cell]) if np.isfinite(distance[view.cell]) else float(distance[cell])
        approach = pose.heading if path <= self.turn_radius else math.atan2(target.z - pose.z, target.x - pose.x)
        turn = self.turn_radius * abs(wrap(view.facing - approach))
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

    def _match(self, unmatched: list[tuple[str, float, float]], wx: float, wz: float) -> str | None:
        """The tracked frontier this edge continues, if any."""
        best = min(unmatched, key=lambda entry: math.hypot(entry[1] - wx, entry[2] - wz), default=None)
        return best[0] if best is not None and math.hypot(best[1] - wx, best[2] - wz) <= self.frontier_match else None

    def _identity(self, state: MapState, unmatched: list[tuple[str, float, float]], wx: float, wz: float
                  ) -> tuple[MapState, str]:
        tracked = self._match(unmatched, wx, wz)
        if tracked is not None:
            unmatched[:] = [entry for entry in unmatched if entry[0] != tracked]
            return state, tracked
        return replace(state, next_frontier=state.next_frontier + 1), f"frontier-{state.next_frontier}"

    def _viewpoint(
        self, state: MapState, middle: tuple[int, int], cells: np.ndarray, pose: MapPose, *, search: FrontierSearch,
        standable_places: list[tuple[str, MapPose]] | None = None,
        failed: tuple[tuple[float, float, float], ...] = (),
    ) -> _Viewpoint:
        """Choose a view of the edge that pays for its approach with new information.

        A view an approach already failed from is not offered again. Standing on the edge itself is the view of last
        resort, worth what it would see; when no view is left, the frontier gains nothing and is not open.
        """
        facing = self._facing(search.unknown, middle, pose)
        banned = self._same_view(middle, facing, failed)
        best = _Viewpoint(middle, state.current, facing,
                          0.0 if banned else self._view_gain(state, search.unknown, middle, facing))
        best_score = -1.0
        place_items = list(state.places.items()) if standable_places is None else standable_places
        for point, facing in self._viewpoint_candidates(middle, cells, pose, search.unknown):
            if not np.isfinite(search.distance[point]) or self._same_view(point, facing, failed):
                continue
            gain = self._view_gain(state, search.unknown, point, facing)
            turn = self.turn_radius * abs(wrap(facing - pose.heading))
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
        """Sample on the long axis of the edge, at standoffs from each sample, looking toward the unseen side and a
        third of the field of view to either side of it."""
        major = int(np.argmax(np.ptp(cells, axis=0)))
        ordered = cells[np.argsort(cells[:, major], kind="stable")]
        first, last = ordered[len(ordered) // 4], ordered[3 * len(ordered) // 4]
        edges = dict.fromkeys((middle, (int(first[0]), int(first[1])), (int(last[0]), int(last[1]))))
        swing = self.view.horizontal_fov / 3
        for edge in edges:
            wx, wz = self.grid.centre(*edge)
            toward = self._facing(unknown, edge, pose)
            for standoff in STANDOFFS:
                back = standoff * self.full_speed
                point = self.grid.cell(wx - back * math.cos(toward), wz - back * math.sin(toward))
                for facing in (toward, wrap(toward - swing), wrap(toward + swing)):
                    yield point, facing

    def _view_gain(self, state: MapState, unknown: np.ndarray, point: tuple[int, int], facing: float) -> float:
        """Estimate unseen cells in view, stopping hypothetical rays at observed obstacles."""
        step = self.view.facing_step
        key = point, facing if step is None else round(facing / step) * step
        entry = state.view_rays.get(key)
        if entry is None:
            px, pz = self.grid.centre(*point)
            entry = g.visible_floor_trace(self.grid, state.observed == g.OCCUPIED, self.gain_view, x=px, z=pz,
                                          heading=facing)
            if len(state.view_rays) >= VIEW_CACHE_SIZE:
                del state.view_rays[next(iter(state.view_rays))]
            state.view_rays[key] = entry
        return NATS_PER_CELL * int(unknown.ravel()[entry[0]].sum())

    def _same_view(self, point: tuple[int, int], facing: float, views: tuple[tuple[float, float, float], ...]) -> bool:
        px, pz = self.grid.centre(*point)
        return any(math.hypot(px - x, pz - z) <= BAN_DISTANCE * self.full_speed and abs(wrap(facing - heading)) <= BAN_TURN
                   for x, z, heading in views)

    @staticmethod
    def _strike(state: MapState, frontier_id: str) -> None:
        state.failed[frontier_id] = state.failed.get(frontier_id, 0) + 1
        if frontier_id in state.views:
            state.failed_views[frontier_id] = (*state.failed_views.get(frontier_id, ()), state.views[frontier_id])

    def count_failed_approaches(self, state: MapState, inputs: UnderstandingInputs) -> MapState:
        """Count each mission abandonment and recovery escalation once against its frontier."""
        mission = inputs.mission
        if mission is not None and mission.abandoned is not None:
            if mission.frame_index > state.last_abandonment:
                state = replace(state, last_abandonment=mission.frame_index)
                self._strike(state, mission.abandoned)
        outcome = inputs.recovery
        if outcome is None or outcome.blamed is None:
            return state
        episode = outcome.episode_id
        if episode in state.handled_episodes or outcome.status not in ("escalated", "stuck"):
            return state
        state.handled_episodes.add(episode)
        self._strike(state, outcome.blamed)
        if outcome.blacklist_until is not None:
            state.blacklist[outcome.blamed] = outcome.blacklist_until
        return state


def _edge_middle(cells: np.ndarray, distance: np.ndarray) -> tuple[int, int]:
    """Prefer a reachable edge cell near the centre to give each frontier a stable identity."""
    reachable = np.isfinite(distance[cells[:, 0], cells[:, 1]])
    centre = cells.mean(axis=0)
    offset = np.hypot(cells[:, 0] - centre[0], cells[:, 1] - centre[1])
    index = int(np.argmin(np.where(reachable, offset, np.inf) if reachable.any() else offset))
    return int(cells[index, 0]), int(cells[index, 1])
