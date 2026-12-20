"""Frontiers: standable floor bordering space the disk might reach once it is seen.

Detection groups the edge cells, identity carries a frontier from one raster to the next, a viewpoint chooses where
to look from and what that view is worth, and failed approaches are counted against the frontier they were for.
"""

from __future__ import annotations

import math
from collections.abc import Iterator
from dataclasses import dataclass, replace

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import Frontier, FrontierClosure
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.state import (
    NATS_PER_CELL,
    MapPose,
    MapState,
    wrap,
)

MIN_FRONTIER_CELLS = 6  # cells to found or keep a frontier
FRONTIER_MATCH = 0.18  # action-seconds
FACING_RADIUS = 0.225  # action-seconds
UNRESOLVED_AFTER = 3  # failed approaches before a frontier is unresolved
STANDOFFS = (0.15, 0.35, 0.55)  # candidate distances from the edge, in action-seconds
GAIN_RANGE = 1.25  # action-seconds: a view gains only the unseen cells it could confirm, within this range
BAN_DISTANCE = 0.10  # action-seconds: a failed view bans candidates this close (under the 0.20 standoff spacing)
BAN_TURN = 0.35  # radians: and facing this close (under the fov/3 facing spacing)
VIEW_CACHE_SIZE = 512
# _viewpoint_candidates samples the edge middle and both quartile cells, at each standoff.
# _viewpoint also keeps the on-edge middle when every standoff is banned. That is the
# stand-cell budget of one generation; approach failures may not retry past it.
EDGE_SAMPLES = 3
# When every sampled stand is banned or unreachable, _viewpoint also tries this many bearings around the middle at
# each standoff (a 22.5 degree step) before the edge can retire as viewpoints_exhausted.
RING_BEARINGS = 16
MAX_STAND_CELLS = EDGE_SAMPLES * len(STANDOFFS) + 1

# T1b. A reachable frontier retires when no unbanned positive-gain candidate remains, or when approach failures fill
# the stand budget first; that closure is attempt_horizon while an actionable candidate would still gain.
# False restores the c2299918 attempt counter so telemetry can be checked alone.
PER_VIEWPOINT_RETIREMENT = True
# Same-state fork: decisions at or before this index keep the attempt counter and facing bans.
FORK_AT: int | None = None


def legacy_retirement(tick: int) -> bool:
    """True when this decision still uses the three-strike retirement and facing-only bans."""
    if FORK_AT is not None and tick <= FORK_AT:
        return True
    return not PER_VIEWPOINT_RETIREMENT


@dataclass(frozen=True, eq=False)
class FrontierSearch:
    """Share the current reachability and sight masks across the viewpoint search."""

    standable: np.ndarray
    unknown: np.ndarray
    distance: np.ndarray
    traversed_centres: np.ndarray | None = None
    # The disk radius ``maybe`` expands unknown cells by. A lip cell is maybe because unknown cells lie this close.
    support_radius: float | None = None


@dataclass(frozen=True, eq=False)
class _Opening:
    """An edge's lip and the other edges' lips, as flat masks over the grid."""

    own: np.ndarray
    foreign: np.ndarray


@dataclass(frozen=True)
class _Viewpoint:
    """Keep a candidate's viewing direction and gain with its stand cell and graph anchor."""

    cell: tuple[int, int]
    anchor: str
    facing: float
    gain: float
    unbanned: int = 0
    # Set only when the stand budget returned this view without scoring: the distinct reachable, unbanned candidates
    # that would still gain and could be issued (anchored), measured without touching the ray cache. Zero means the
    # budget and the geometry agree.
    remaining: int = 0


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
        self.frontier_closures: tuple[FrontierClosure, ...] = ()

    def detect(
        self, state: MapState, maybe: np.ndarray, pose: MapPose, search: FrontierSearch, *, tick: int = 0,
    ) -> tuple[MapState, tuple[Frontier, ...]]:
        """Standable cells bordering ones the disk might reach once seen, grouped and tracked by identity.

        The middle of the edge gives the cluster a stable identity. Viewpoints
        sample along that edge and stand back where the camera can see past it.
        Reach includes the path to the viewpoint and the turn to face it.
        """
        edge = search.standable & g.within_radius(maybe, 1.5 * self.grid.resolution, self.grid.resolution)
        found: list[tuple[str, float, float]] = []
        frontiers = []
        previous = list(state.frontiers)
        unmatched = list(state.frontiers)
        minimum = MIN_FRONTIER_CELLS if search.traversed_centres is None else 1
        standable_places = [
            (name, place) for name, place in state.places.items()
            if search.standable[self.grid.cell(place.x, place.z)]
        ]
        drop_reason: dict[str, str] = {}
        drop_unbanned: dict[str, int] = {}
        lips: dict[str, tuple[int, ...]] = {}
        statuses: dict[str, str] = {}
        unbanned: dict[str, int] = {}
        closures: list[FrontierClosure] = []
        for cells, opening in self._edges(state, edge, maybe, search, minimum):
            cell = _edge_middle(cells, search.distance)
            wx, wz = self.grid.centre(*cell)
            founding = len(cells) >= MIN_FRONTIER_CELLS or (
                search.traversed_centres is not None and search.traversed_centres[tuple(cells.T)].any())
            tracked = self._match(unmatched, wx, wz)
            if not founding and tracked is None:
                continue
            failed = () if tracked is None else state.failed_views.get(tracked, ())
            viewpoint = self._viewpoint(state, cell, cells, pose, search=search, standable_places=standable_places,
                                        failed=failed, tick=tick, opening=opening)
            if not founding and (viewpoint.gain <= 0 or not _viewable(search.distance, cell, viewpoint)):
                # A shrunken frontier keeps its identity only while it can still be seen into and reached.
                if tracked is not None:
                    drop_reason[tracked] = (
                        _exhausted_kind(viewpoint) if _viewable(search.distance, cell, viewpoint) else "unreachable"
                    )
                    drop_unbanned[tracked] = viewpoint.unbanned
                continue
            state, frontier_id = self._identity(state, unmatched, wx, wz)
            found.append((frontier_id, wx, wz))
            previous_view = state.views.get(frontier_id)
            state.views[frontier_id] = (*self.grid.centre(*viewpoint.cell), viewpoint.facing)
            frontier, kind = self._frontier(
                state, pose, frontier_id, viewpoint, cell=cell, distance=search.distance, tick=tick,
            )
            frontiers.append(frontier)
            lips[frontier_id] = self._lip_indices(cells, maybe)
            statuses[frontier_id] = frontier.status
            unbanned[frontier_id] = viewpoint.unbanned
            previous_status = state.frontier_status.get(frontier_id)
            if kind is not None and previous_status != frontier.status and previous_status in (None, "open"):
                support_view = previous_view if previous_view is not None else state.views.get(frontier_id)
                closures.append(self._closure(
                    state, frontier_id, kind, viewpoint.unbanned, support_view, lips[frontier_id],
                ))
        found_ids = {item[0] for item in found}
        for frontier_id, _wx, _wz in previous:
            if frontier_id in found_ids:
                continue
            kind = self._disappearance_kind(state, frontier_id, drop_reason.get(frontier_id))
            closures.append(self._closure(
                state, frontier_id, kind,
                drop_unbanned.get(frontier_id, state.frontier_unbanned.get(frontier_id, 0)),
                state.views.get(frontier_id), state.frontier_lips.get(frontier_id, ()),
            ))
        self._record_edges(state, search, lips, statuses, unbanned)
        self.frontier_closures = tuple(closures)
        if closures:
            state = replace(state, last_frontier_closures=self.frontier_closures)
        return replace(state, frontiers=found), tuple(frontiers)

    def _edges(self, state: MapState, edge: np.ndarray, maybe: np.ndarray, search: FrontierSearch, minimum: int,
               ) -> Iterator[tuple[np.ndarray, _Opening | None]]:
        """Each edge cluster with its opening: its own lip, and the lips of the other edges a frontier can hold.

        A cluster can hold a frontier if it is big enough to found one, or lies within the match distance of a
        frontier from the previous raster. A view of an edge is not credited with cells its rays first reach
        through another such edge's lip; see ``_view_gain``.
        """
        clusters = g.clusters(edge, min_cells=minimum)
        lips = [self._lip_indices(cells, maybe) for cells in clusters]
        held = [len(cells) >= MIN_FRONTIER_CELLS
                or self._match(list(state.frontiers), *self.grid.centre(*_edge_middle(cells, search.distance)))
                is not None for cells in clusters]
        claims = np.zeros(state.observed.size, np.int32)
        for lip, holds in zip(lips, held, strict=True):
            if holds and lip:
                claims[np.unique(np.asarray(lip, dtype=np.intp))] += 1
        for cells, lip, holds in zip(clusters, lips, held, strict=True):
            own = self._opening(state, lip)
            yield cells, None if own is None else _Opening(own, (claims - (own if holds else 0)) > 0)

    def _record_edges(
        self, state: MapState, search: FrontierSearch, lips: dict[str, tuple[int, ...]], statuses: dict[str, str],
        unbanned: dict[str, int],
    ) -> None:
        """Replace each published identity's lip, its witness, status and unbanned count."""
        state.frontier_lips.clear()
        state.frontier_lips.update(lips)
        state.frontier_witness.clear()
        state.frontier_witness.update({key: self._lip_witness(state, lip, search) for key, lip in lips.items()})
        state.frontier_status.clear()
        state.frontier_status.update(statuses)
        state.frontier_unbanned.clear()
        state.frontier_unbanned.update(unbanned)

    def _frontier(
        self, state: MapState, pose: MapPose, frontier_id: str, view: _Viewpoint, *,
        cell: tuple[int, int], distance: np.ndarray, tick: int = 0,
    ) -> tuple[Frontier, str | None]:
        failures = state.failed.get(frontier_id, 0)
        # An open frontier must promise something: one no reachable view gains from is set aside, not chased.
        # The attempt counter retires a frontier only on the legacy path. Per-viewpoint retirement
        # waits until every unbanned candidate gains nothing, or until the stand budget is spent.
        finite = _viewable(distance, cell, view)
        legacy = legacy_retirement(tick)
        if not finite:
            status, kind = "unreachable", "unreachable"
        elif view.gain <= 0:
            status, kind = "unresolved", _exhausted_kind(view)
        elif legacy and failures >= UNRESOLVED_AFTER:
            status, kind = "unresolved", "attempt_horizon"
        else:
            status, kind = "open", None
        target = MapPose(*self.grid.centre(*view.cell), view.facing)
        x, z, facing = target.relative_to(self.origin, self.full_speed)
        path = float(distance[view.cell]) if np.isfinite(distance[view.cell]) else float(distance[cell])
        turn = self._arrival_turn(pose, view.cell, view.facing, path)
        return Frontier(
            frontier_id, view.anchor, x, z, facing, "open_sector", view.gain,
            (path + turn) / self.full_speed if status != "unreachable" else math.inf, 0.0, status, failures,
            state.blacklist.get(frontier_id, 0),
        ), kind

    def _arrival_turn(self, pose: MapPose, cell: tuple[int, int], facing: float, path: float) -> float:
        """Turn left on arriving at ``cell`` to face ``facing``, in action-seconds.

        Within a turn radius the robot turns where it stands; farther away it arrives along the bearing from its
        pose to the stand. Ranking and the published reach both use this, so a far view is not charged for the
        robot's current heading, which it leaves behind on the way.
        """
        if path <= self.turn_radius:
            approach = pose.heading
        else:
            sx, sz = self.grid.centre(*cell)
            approach = math.atan2(sz - pose.z, sx - pose.x)
        return self.turn_radius * abs(wrap(facing - approach))

    def _departure_turn(self, pose: MapPose, cell: tuple[int, int], path: float) -> float:
        """Turn from the current heading onto the bearing to a far ``cell``, in action-seconds; none within a radius.

        Ranking adds this to the arrival turn, so a view behind the robot is not ranked as if the robot already faced
        the way there. The published reach is left as it was.
        """
        if path <= self.turn_radius:
            return 0.0
        sx, sz = self.grid.centre(*cell)
        return self.turn_radius * abs(wrap(math.atan2(sz - pose.z, sx - pose.x) - pose.heading))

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
        failed: tuple[tuple[float, float, float], ...] = (), tick: int = 0,
        opening: np.ndarray | _Opening | None = None,
    ) -> _Viewpoint:
        """Choose a view of the edge that pays for its approach with new information.

        A view an approach already failed from is not offered again. Standing on the edge itself is the view of last
        resort, worth what it would see; when no view is left, the frontier gains nothing and is not open.
        Approach failures ban the whole stand cell. Once those stands fill the candidate budget, nothing further
        is offered, including a stand the edge has drifted onto. With ``opening`` (this edge's lip, flat) every
        candidate gains only what it would see through this edge; see ``_view_gain``.
        """
        facing = self._facing(search.unknown, middle, pose)
        if not legacy_retirement(tick) and self._approach_stands(failed) >= MAX_STAND_CELLS:
            # The stand budget retires the edge whatever its candidates would gain. Count them anyway, so the
            # closure says whether the geometry was exhausted or the budget ran out first (attempt_horizon).
            place_items = list(state.places.items()) if standable_places is None else standable_places
            unbanned, remaining = self._measure_offers(state, middle, cells, pose, search=search, failed=failed,
                                                       facing=facing, opening=opening, place_items=place_items)
            return _Viewpoint(middle, state.current, facing, 0.0, unbanned, remaining)
        banned = self._same_view(middle, facing, failed)
        best = _Viewpoint(middle, state.current, facing,
                          0.0 if banned else self._view_gain(state, search.unknown, middle, facing, opening=opening))
        unbanned = 0 if banned or not np.isfinite(search.distance[middle]) else 1
        place_items = list(state.places.items()) if standable_places is None else standable_places
        candidates = self._viewpoint_candidates(middle, cells, pose, search.unknown)
        best, unbanned = self._best_view(state, candidates, pose=pose, search=search, place_items=place_items,
                                         failed=failed, best=best, unbanned=unbanned, opening=opening)
        if unbanned == 0 or best.gain <= 0:
            # Every sampled stand is banned, off the reachable set, or sees nothing new from where it is. That does
            # not show the edge cannot be seen: stands around the middle at the same standoffs, facing it, are
            # offered before the edge retires. A reachable stand that gains nothing is available, not useful.
            ring = self._ring_candidates(middle)
            best, unbanned = self._best_view(state, ring, pose=pose, search=search, place_items=place_items,
                                             failed=failed, best=best, unbanned=unbanned, opening=opening)
        return replace(best, unbanned=unbanned)

    def _best_view(
        self, state: MapState, candidates: Iterator[tuple[tuple[int, int], float]], *, pose: MapPose,
        search: FrontierSearch, place_items: list[tuple[str, MapPose]],
        failed: tuple[tuple[float, float, float], ...], best: _Viewpoint, unbanned: int,
        opening: np.ndarray | _Opening | None = None,
    ) -> tuple[_Viewpoint, int]:
        """The best-scoring anchored view among ``candidates`` that beats ``best``, and the unbanned count so far."""
        best_score = -1.0
        unanchored: list[tuple[float, _Viewpoint]] = []  # scored positive views with no straight segment from a place
        for point, facing in candidates:
            reachable = bool(np.isfinite(search.distance[point]))
            same = self._same_view(point, facing, failed)
            if reachable and not same:
                unbanned += 1
            if not reachable or same:
                continue
            gain = self._view_gain(state, search.unknown, point, facing, opening=opening)
            if gain <= 0 < best.gain:
                # A view that gains nothing never displaces a positive one: best_score starts below zero, so
                # without this a zero-gain stand would replace the positive edge middle and retire the frontier.
                continue
            path = float(search.distance[point])
            turn = self._arrival_turn(pose, point, facing, path) + self._departure_turn(pose, point, path)
            score = gain / (self.turn_radius + float(search.distance[point]) + turn)
            if score <= best_score:
                continue
            anchor = self._straight_anchor(search.standable, place_items, point)
            if anchor is None:
                if gain > 0:
                    unanchored.append((score, _Viewpoint(point, "", facing, gain)))
                continue
            best_score, best = score, _Viewpoint(point, anchor, facing, gain)
        if best.gain <= 0 and unanchored:
            # The middle gains nothing (banned or blind) and no positive view has a straight segment from a place.
            # A reachable, unbanned view that gains is still legal: anchor it where its reach path meets a place.
            best = self._descent_view(search, place_items, unanchored) or best
        return best, unbanned

    def _measure_offers(
        self, state: MapState, middle: tuple[int, int], cells: np.ndarray, pose: MapPose, *, search: FrontierSearch,
        failed: tuple[tuple[float, float, float], ...], facing: float, opening: np.ndarray | _Opening | None,
        place_items: list[tuple[str, MapPose]],
    ) -> tuple[int, int]:
        """Distinct reachable unbanned offers (middle, sampled and ring), and how many are actionable, without scoring.

        Actionable means the offer gains and selection could issue it: the middle (anchored where the robot is), or
        a stand with a straight segment from a place or a reach path that meets one (``_descent_meet``). A finite
        distance alone is not enough. Gains use the same rule as ``_view_gain`` but never fill the ray cache, so a
        measurement cannot change a later trace.
        """
        offers = dict.fromkeys([(middle, float(facing)),
                                *((point, float(f)) for point, f in self._viewpoint_candidates(
                                    middle, cells, pose, search.unknown)),
                                *((point, float(f)) for point, f in self._ring_candidates(middle))])
        unbanned = remaining = 0
        for point, view_facing in offers:
            if not np.isfinite(search.distance[point]) or self._same_view(point, view_facing, failed):
                continue
            unbanned += 1
            entry = self._trace(state, point, view_facing, store=False)
            if not _credited(state, search.unknown, entry, opening).any():
                continue
            remaining += point == middle or self._actionable(search, place_items, point)
        return unbanned, remaining

    def _actionable(self, search: FrontierSearch, place_items: list[tuple[str, MapPose]], point: tuple[int, int]
                    ) -> bool:
        """Whether an approach can be issued to ``point``: a straight anchor, or a reach path that meets one."""
        if self._straight_anchor(search.standable, place_items, point) is not None:
            return True
        return self._descent_meet(point, search, place_items) is not None

    def _ring_candidates(self, middle: tuple[int, int]) -> Iterator[tuple[tuple[int, int], float]]:
        """Stands evenly around the edge middle at each standoff, each facing the middle."""
        mx, mz = self.grid.centre(*middle)
        seen: set[tuple[int, int]] = set()
        for standoff in STANDOFFS:
            back = standoff * self.full_speed
            for k in range(RING_BEARINGS):
                bearing = wrap(2 * math.pi * k / RING_BEARINGS)
                point = self.grid.cell(mx - back * math.cos(bearing), mz - back * math.sin(bearing))
                if point in seen or point == middle:
                    continue
                seen.add(point)
                yield point, bearing

    def _straight_anchor(self, standable: np.ndarray, place_items: list[tuple[str, MapPose]],
                         cell: tuple[int, int]) -> str | None:
        """The nearest place with a clear straight segment to ``cell``, which an approach can follow."""
        cx, cz = self.grid.centre(*cell)
        places = sorted(place_items, key=lambda entry: math.hypot(entry[1].x - cx, entry[1].z - cz))
        return next((name for name, place in places
                     if g.segment_clear(standable, self.grid, (place.x, place.z), (cx, cz))), None)

    def _descent_view(self, search: FrontierSearch, place_items: list[tuple[str, MapPose]],
                      unanchored: list[tuple[float, _Viewpoint]]) -> _Viewpoint | None:
        """The best-scoring unanchored view whose reach path meets a straight segment from a place, anchored at that
        place; a higher-scoring view whose path stalls first does not hide it. None when no path meets one."""
        for _score, view in sorted(unanchored, key=lambda entry: -entry[0]):
            met = self._descent_meet(view.cell, search, place_items)
            if met is not None:
                return replace(view, anchor=met[1])
        return None

    def _descent_meet(self, point: tuple[int, int], search: FrontierSearch,
                      place_items: list[tuple[str, MapPose]]) -> tuple[tuple[int, int], str] | None:
        """Walking ``point``'s reach path down the distance field, the first cell with a clear straight segment from
        a place, and that place; None if the path stalls first."""
        distance = search.distance
        nx, nz = distance.shape
        cell = point
        while (anchor := self._straight_anchor(search.standable, place_items, cell)) is None:
            i, j = cell
            step = min(((i + a, j + b) for a in (-1, 0, 1) for b in (-1, 0, 1)
                        if (a or b) and 0 <= i + a < nx and 0 <= j + b < nz), key=lambda c: distance[c])
            descends = bool(distance[step] < distance[cell])
            if not descends:
                return None
            cell = step
        return cell, anchor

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

    def _view_gain(self, state: MapState, unknown: np.ndarray, point: tuple[int, int], facing: float, *,
                   opening: np.ndarray | _Opening | None = None) -> float:
        """Estimate unseen cells in view, stopping hypothetical rays at observed obstacles and wall faces.

        A ray also stops at an occluder it would cross between two samples. After tracing, a cell the fused scans
        already imaged as floor at its centre (``MapState.gain_seen``) is not counted; it never stops a ray.

        With ``opening`` (a flat mask of the edge's lip) a view gains for this edge only the cells seen along a ray
        that has entered the lip at or before them. Unseen cells a stand sees past some other edge, or through a
        gap beside this one, belong to that edge's views. Without it every counted cell in view gains.

        With an ``_Opening`` (what detect passes) the rule is first lip entered: a cell is not counted only when every
        ray reaching it entered another edge's lip before this edge's. A cell reached through no lip at all is still
        counted: no other edge can claim it. The bare lip mask (r22's rule, kept for comparison) dropped such cells
        too, and with them the V3+0 room behind frontier-14 (runs/fixloop/R2/r23-e10/probe/attr-ctl-V3s0).
        """
        entry = self._trace(state, point, facing, store=True)
        return NATS_PER_CELL * int(_credited(state, unknown, entry, opening).sum())

    def _opening(self, state: MapState, lip: tuple[int, ...]) -> np.ndarray | None:
        """The lip as a flat mask for ``_view_gain``; None (every cell in view gains) for an empty lip."""
        if not lip:
            return None
        mask = np.zeros(state.observed.size, bool)
        mask[np.asarray(lip, dtype=np.intp)] = True
        return mask

    def _trace(self, state: MapState, point: tuple[int, int], facing: float, *, store: bool,
               x: float | None = None, z: float | None = None) -> tuple[np.ndarray, ...]:
        """The cached gain trace for a stand and facing; a miss traces against the current gain occluders.

        The cache holds traces from a stand cell's centre, keyed by the exact facing traced. A key rounded to
        ``facing_step`` returned whichever facing in the step filled it first, so a view's rays depended on the
        order views were scored. A trace from any other origin neither reads nor fills the cache.
        """
        centre = self.grid.centre(*point)
        px, pz = centre if x is None or z is None else (x, z)
        centred = (px, pz) == centre
        key = point, float(facing)
        entry = state.view_rays.get(key) if centred else None
        if entry is None or len(entry) < 6:
            entry = g.visible_floor_trace(self.grid, state.occluders(), self.gain_view, x=px, z=pz,
                                          heading=facing, crossing=True, per_ray=True)
            if store and centred:
                if len(state.view_rays) >= VIEW_CACHE_SIZE:
                    del state.view_rays[next(iter(state.view_rays))]
                state.view_rays[key] = entry
        return entry

    def _same_view(self, point: tuple[int, int], facing: float, views: tuple[tuple[float, float, float], ...]) -> bool:
        """A facing ban matches distance and heading. A stand-cell ban (NaN heading) matches distance only."""
        px, pz = self.grid.centre(*point)
        limit = BAN_DISTANCE * self.full_speed
        for x, z, heading in views:
            if math.hypot(px - x, pz - z) > limit:
                continue
            if math.isnan(heading) or abs(wrap(facing - heading)) <= BAN_TURN:
                return True
        return False

    def _approach_stands(self, views: tuple[tuple[float, float, float], ...]) -> int:
        """Distinct stand cells banned across every facing, clustered inside the ban radius."""
        limit = BAN_DISTANCE * self.full_speed
        stands: list[tuple[float, float]] = []
        for x, z, heading in views:
            if not math.isnan(heading):
                continue
            if any(math.hypot(x - sx, z - sz) <= limit for sx, sz in stands):
                continue
            stands.append((x, z))
        return len(stands)

    def _strike(self, state: MapState, frontier_id: str, *, stand: bool = False, tick: int = 0) -> None:
        """Record one failed approach.

        Arrival bans the reached ``(x, z, facing)``. An approach failure (timeout or recovery
        escalation without arrival) bans the stand cell across every facing. The legacy path
        always bans the facing, which is what c2299918 recorded.
        """
        state.failed[frontier_id] = state.failed.get(frontier_id, 0) + 1
        if frontier_id not in state.views:
            return
        x, z, facing = state.views[frontier_id]
        banned_facing = math.nan if stand and not legacy_retirement(tick) else facing
        state.failed_views[frontier_id] = (*state.failed_views.get(frontier_id, ()), (x, z, banned_facing))

    def count_failed_approaches(self, state: MapState, inputs: UnderstandingInputs) -> MapState:
        """Count each mission abandonment and recovery escalation once against its frontier."""
        mission = inputs.mission
        if mission is not None and mission.abandoned is not None:
            if mission.frame_index > state.last_abandonment:
                state = replace(state, last_abandonment=mission.frame_index)
                # The strike lands on this memory tick. The fork gate uses that tick, so the
                # abandonment published at FORK_AT is the first one scored under the new rule.
                stand = getattr(mission, "abandon_kind", None) == "approach"
                self._strike(state, mission.abandoned, stand=stand, tick=inputs.frame_index)
        outcome = inputs.recovery
        if outcome is None or outcome.blamed is None:
            return state
        episode = outcome.episode_id
        if episode in state.handled_episodes or outcome.status not in ("escalated", "stuck"):
            return state
        state.handled_episodes.add(episode)
        # Recovery escalation did not arrive: ban the stand cell, not one facing.
        self._strike(state, outcome.blamed, stand=True, tick=inputs.frame_index)
        if outcome.blacklist_until is not None:
            state.blacklist[outcome.blamed] = outcome.blacklist_until
        return state

    def _lip_indices(self, cells: np.ndarray, maybe: np.ndarray) -> tuple[int, ...]:
        """Unknown cells of this edge: the maybe-lip touching the standable cluster."""
        height, width = maybe.shape
        found: list[int] = []
        seen: set[int] = set()
        for i, j in cells:
            ii, jj = int(i), int(j)
            for di in (-1, 0, 1):
                ni = ii + di
                if ni < 0 or ni >= height:
                    continue
                for dj in (-1, 0, 1):
                    nj = jj + dj
                    if nj < 0 or nj >= width or not maybe[ni, nj]:
                        continue
                    flat = ni * width + nj
                    if flat in seen:
                        continue
                    seen.add(flat)
                    found.append(flat)
        return tuple(found)

    def _lip_witness(self, state: MapState, lip: tuple[int, ...], search: FrontierSearch) -> tuple[int, ...]:
        """The unknown cells that make this lip maybe: unseen cells within the support radius of a lip cell.

        ``maybe`` expands unknown cells by the disk radius, so a lip cell can itself be known floor. Its witness is
        the cells still unknown in ``observed`` (not wall moat) that put it within reach. Observation can only be
        claimed for a lip whose witness was non-empty when it was recorded.
        """
        if not lip:
            return ()
        cells = np.zeros(state.observed.shape, bool)
        cells.ravel()[np.asarray(lip, dtype=np.intp)] = True
        radius = 1.5 * self.grid.resolution if search.support_radius is None else search.support_radius
        near = g.within_radius(cells, radius, self.grid.resolution)
        return tuple(int(index) for index in np.flatnonzero(near & search.unknown & (state.observed == g.UNKNOWN)))

    def _count_unknown_flat(self, state: MapState, indices: tuple[int, ...]) -> int:
        if not indices:
            return 0
        observed = state.observed.ravel()
        return sum(1 for index in indices if observed[index] == g.UNKNOWN)

    def _unknown_in_view(self, state: MapState, view: tuple[float, float, float] | None) -> int:
        """Unknown cells the stored viewpoint would still confirm. Does not touch the ray cache."""
        if view is None:
            return 0
        px, pz, facing = view
        entry = self._trace(state, self.grid.cell(px, pz), facing, store=False, x=px, z=pz)
        return int((state.observed.ravel()[entry[0]] == g.UNKNOWN).sum())

    def _closure(
        self, state: MapState, frontier_id: str, kind: str, unbanned: int,
        view: tuple[float, float, float] | None, lip: tuple[int, ...],
    ) -> FrontierClosure:
        # The obligation is the previous viewpoint's unseen cells. The lip is the fallback
        # when that view was never stored. A legacy counter retirement can still show a remainder.
        retained = self._unknown_in_view(state, view)
        if retained == 0:
            retained = self._count_unknown_flat(state, lip)
        return FrontierClosure(
            frontier_id, kind, retained, retained * self.grid.resolution ** 2, unbanned,  # type: ignore[arg-type]
        )

    def _disappearance_kind(self, state: MapState, frontier_id: str, drop: str | None) -> str:
        """An identity that left the raster: observed if its recorded lip and the lip's witness are resolved.

        The evidence is at least one recorded lip cell and none of them still unknown in ``observed``, and a
        non-empty witness (the unknown cells behind the lip when it was recorded) none of which is still unknown in
        ``observed``. An empty lip or an empty witness proves nothing. Gain occluders (``MapState.occluders``),
        the wall moat and the gain-only seen bit never count: they leave ``observed`` unchanged.
        """
        lip = state.frontier_lips.get(frontier_id, ())
        witness = state.frontier_witness.get(frontier_id, ())
        if (lip and self._count_unknown_flat(state, lip) == 0
                and witness and self._count_unknown_flat(state, witness) == 0):
            return "observed_closed"
        if drop == "unreachable":
            return "unreachable"
        if drop == "viewpoints_exhausted":
            return "viewpoints_exhausted"
        return "identity_lost"


def _counted(state: MapState, unknown: np.ndarray, rays: np.ndarray) -> np.ndarray:
    """Which traced cells a view gains: unknown ones the fused scans have not already imaged as floor."""
    counted = unknown.ravel()[rays]
    if state.gain_seen is not None:
        counted = counted & ~state.gain_seen.ravel()[rays]
    return counted


def _credited(state: MapState, unknown: np.ndarray, entry: tuple[np.ndarray, ...],
              opening: np.ndarray | _Opening | None) -> np.ndarray:
    """Per traced cell a view is credited with for its edge: every counted cell, or by the opening's lip rule."""
    if opening is None:
        return _counted(state, unknown, entry[0])
    if isinstance(opening, _Opening):
        return _counted(state, unknown, _first_lip(entry, opening))
    return _counted(state, unknown, _through(entry, opening))


def _through(entry: tuple[np.ndarray, ...], opening: np.ndarray) -> np.ndarray:
    """The traced far cells some ray reaches after entering ``opening`` (that cell included), unique and flat."""
    ray_cells, far_from = entry[4], int(entry[5][0])
    valid = ray_cells >= 0
    entered = np.logical_or.accumulate(valid & opening[np.where(valid, ray_cells, 0)], axis=1) & valid
    entered[:, :far_from] = False
    return np.unique(ray_cells[entered])


def _first_lip(entry: tuple[np.ndarray, ...], opening: _Opening) -> np.ndarray:
    """The traced far cells some ray reaches without entering a foreign lip before the edge's own, unique and flat."""
    ray_cells, far_from = entry[4], int(entry[5][0])
    valid = ray_cells >= 0
    index = np.where(valid, ray_cells, 0)
    samples = ray_cells.shape[1]
    # Per ray, the first sample in each lip (``samples`` when the ray never enters it). A ray that enters a foreign
    # lip strictly before its own credits nothing from there on, including the own lip it reaches later; a sample in
    # both lips at once counts as entering its own.
    first_own = _first_index(valid & opening.own[index], samples)
    first_foreign = _first_index(valid & opening.foreign[index], samples)
    stop = np.where(first_foreign < first_own, first_foreign, samples)
    credited = valid & (np.arange(samples)[None, :] < stop[:, None])
    credited[:, :far_from] = False
    return np.unique(ray_cells[credited])


def _first_index(hits: np.ndarray, samples: int) -> np.ndarray:
    """Per row, the first True column of ``hits``, or ``samples`` when there is none."""
    return np.where(hits.any(axis=1), hits.argmax(axis=1), samples)


def _exhausted_kind(view: _Viewpoint) -> str:
    """viewpoints_exhausted when no unbanned candidate gains; attempt_horizon when the stand budget cut one off."""
    return "attempt_horizon" if view.remaining > 0 else "viewpoints_exhausted"


def _viewable(distance: np.ndarray, cell: tuple[int, int], view: _Viewpoint) -> bool:
    """Whether the robot can get where it sees the edge: onto the edge itself, or onto its chosen view stand.

    An edge across a gap the disk cannot pass (a narrow opening, an inflated corner) is still worth seeing into from
    a stand on this side; only when neither the edge nor its view can be reached is the frontier unreachable.
    """
    return bool(np.isfinite(distance[cell]) or np.isfinite(distance[view.cell]))


def _edge_middle(cells: np.ndarray, distance: np.ndarray) -> tuple[int, int]:
    """Prefer a reachable edge cell near the centre to give each frontier a stable identity."""
    reachable = np.isfinite(distance[cells[:, 0], cells[:, 1]])
    centre = cells.mean(axis=0)
    offset = np.hypot(cells[:, 0] - centre[0], cells[:, 1] - centre[1])
    index = int(np.argmin(np.where(reachable, offset, np.inf) if reachable.any() else offset))
    return int(cells[index, 0]), int(cells[index, 1])
