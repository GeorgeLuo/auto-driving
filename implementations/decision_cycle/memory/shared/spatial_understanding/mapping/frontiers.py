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

MIN_FRONTIER_CELLS = 6
FRONTIER_MATCH = 0.18  # action-seconds
FACING_RADIUS = 0.225  # action-seconds
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
STANDOFFS = (0.0, 0.15, 0.3)  # candidate distances from the edge, in action-seconds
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

    def _identity(self, state: MapState, unmatched: list[tuple[str, float, float]], wx: float, wz: float
                  ) -> tuple[MapState, str]:
        best = min(unmatched, key=lambda entry: math.hypot(entry[1] - wx, entry[2] - wz), default=None)
        if best is not None and math.hypot(best[1] - wx, best[2] - wz) <= self.frontier_match:
            unmatched.remove(best)
            return state, best[0]
        return replace(state, next_frontier=state.next_frontier + 1), f"frontier-{state.next_frontier}"

    def _viewpoint(
        self, state: MapState, middle: tuple[int, int], cells: np.ndarray, pose: MapPose, *, search: FrontierSearch,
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

    def count_failed_approaches(self, state: MapState, inputs: UnderstandingInputs) -> MapState:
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


def _edge_middle(cells: np.ndarray, distance: np.ndarray) -> tuple[int, int]:
    """Prefer a reachable edge cell near the centre to give each frontier a stable identity."""
    reachable = np.isfinite(distance[cells[:, 0], cells[:, 1]])
    centre = cells.mean(axis=0)
    offset = np.hypot(cells[:, 0] - centre[0], cells[:, 1] - centre[1])
    index = int(np.argmin(np.where(reachable, offset, np.inf) if reachable.any() else offset))
    return int(cells[index, 0]), int(cells[index, 1])
