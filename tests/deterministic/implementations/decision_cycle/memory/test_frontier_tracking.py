"""Check frontier identity hysteresis and that an open frontier always promises a view."""

import unittest
from dataclasses import replace
from unittest.mock import patch

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import (
    MAX_STAND_CELLS, MIN_FRONTIER_CELLS, FrontierSearch, FrontierTracker, _edge_middle,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.state import MapPose, MapState
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission

GRID = g.FloorGrid(4, 4, 0.025)
POSE = MapPose(0, 0, 0)


def _search(width: int, *, wall: bool = False) -> tuple[MapState, np.ndarray, FrontierSearch]:
    """Standable floor up to a cut; beyond it, ``width`` cells of unseen floor the disk might reach (or a wall)."""
    x, _ = GRID.centres()
    cut = GRID.cell(0.5, 0)[0]
    centre = GRID.cell(0, 0)[1]
    standable = np.zeros(GRID.shape, bool)
    standable[:cut] = True
    maybe = np.zeros(GRID.shape, bool)
    maybe[cut:cut + 2, centre:centre + width] = True
    observed = np.full(GRID.shape, g.FREE, np.int8)
    observed[cut:] = g.OCCUPIED if wall else g.UNKNOWN
    observed[maybe] = g.OCCUPIED if wall else g.UNKNOWN
    distance = np.where(standable, np.hypot(x, 0), np.inf)
    state = MapState(observed, np.zeros(GRID.shape, bool), places={"place-0": POSE})
    return state, maybe, FrontierSearch(standable, observed == g.UNKNOWN, distance)


class FrontierTrackingTests(unittest.TestCase):
    def setUp(self):
        self.tracker = FrontierTracker(GRID, POSE, g.GridView(1.6, 0.12, 3.0), full_speed=1, turn_radius=0.3)

    def test_shrunken_edge_keeps_its_identity_while_a_view_gains_and_retires_when_none_does(self):
        # T1b: an edge that drops below the founding size is still a reachable frontier while a view of it gains. It
        # retires as viewpoints_exhausted once nothing does, never as a lost identity (c2299918 dropped it at once).
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        self.assertEqual(len(founded), 1)
        name = founded[0].frontier_id
        shrunk, maybe, search = _search(1)  # two cells of unseen floor
        state, kept = self.tracker.detect(replace_observed(state, shrunk), maybe, POSE, search)
        self.assertEqual([(f.frontier_id, f.status) for f in kept], [(name, "open")])
        self.assertGreater(kept[0].expected_gain, 0)
        walled, maybe, search = _search(1, wall=True)
        _, gone = self.tracker.detect(replace_observed(state, walled), maybe, POSE, search)
        self.assertEqual(gone, ())
        self.assertEqual([(c.frontier_id, c.closure_kind) for c in self.tracker.frontier_closures],
                         [(name, "viewpoints_exhausted")])

    def test_shrunken_edge_is_not_kept_by_gain_its_view_finds_elsewhere(self):
        # P2+1 r10 d7-d10: a 4-cell fragment with one witness cell stayed open at 622-730 nats from floor elsewhere in
        # its view. A fragment keeps its identity only when the view counts a cell behind its own lip.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        name = founded[0].frontier_id
        shrunk, maybe, search = _search(1)
        cut, centre = GRID.cell(0.5, 0)[0], GRID.cell(0, 0)[1]
        # Everything within the support radius of the fragment's lip is seen floor; unseen floor lies beyond it.
        shrunk.observed[cut - 2:cut + 5, centre - 3:centre + 5] = g.FREE
        search = replace(search, unknown=shrunk.observed == g.UNKNOWN)
        tracker = FrontierTracker(GRID, POSE, g.GridView(1.6, 0.12, 3.0), full_speed=1, turn_radius=0.3)
        view = tracker._viewpoint(shrunk, _edge_middle(np.argwhere(search.standable & g.within_radius(
            maybe, 1.5 * GRID.resolution, GRID.resolution)), search.distance),
            np.argwhere(search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution)), POSE,
            search=search)
        self.assertGreater(view.gain, 0)  # the view still gains on unrelated floor
        _, kept = self.tracker.detect(replace_observed(state, shrunk), maybe, POSE, search)
        self.assertEqual(kept, ())
        self.assertEqual([(c.frontier_id, c.closure_kind) for c in self.tracker.frontier_closures],
                         [(name, "identity_lost")])

    def test_shrunken_edge_whose_witness_is_already_imaged_floor_is_kept_while_its_view_reaches_it(self):
        # V2+2 d164, S3+0 d123, P3+0 d137 under r11: a one-cell witness imaged at its centre (gain_seen) adds no gain and
        # never stops a ray, so no view could "count" it and the identity was dropped. Reaching it is enough.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        name = founded[0].frontier_id
        shrunk, maybe, search = _search(1)
        cut, centre = GRID.cell(0.5, 0)[0], GRID.cell(0, 0)[1]
        imaged = np.zeros(GRID.shape, bool)
        imaged[cut - 2:cut + 5, centre - 3:centre + 5] = shrunk.observed[cut - 2:cut + 5, centre - 3:centre + 5] == g.UNKNOWN
        shrunk = replace(shrunk, gain_seen=imaged)
        _, kept = self.tracker.detect(replace_observed(state, shrunk), maybe, POSE, search)
        self.assertEqual([(f.frontier_id, f.status) for f in kept], [(name, "open")])
        self.assertGreater(kept[0].expected_gain, 0)  # gain comes from unseen floor beyond the imaged patch

    def test_fragment_whose_view_counts_its_witness_continues_before_one_that_only_reaches_imaged_floor(self):
        # V1+1 d52 under r12: frontier-14 went to a nearer fragment whose one witness cell was already imaged while a
        # second fragment, whose view counted its witness, was left without an identity.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        name = founded[0].frontier_id
        fresh, _, search = _search(MIN_FRONTIER_CELLS)
        cut, centre = GRID.cell(0.5, 0)[0], GRID.cell(0, 0)[1]
        maybe = np.zeros(GRID.shape, bool)
        maybe[cut:cut + 2, centre + 2] = True  # nearer fragment, at the old middle
        maybe[cut:cut + 2, centre + 6] = True  # farther fragment, still within the match radius
        imaged = np.zeros(GRID.shape, bool)
        imaged[cut - 2:cut + 4, centre:centre + 4] = True  # everything behind the nearer lip was imaged at its centre
        fresh = replace(fresh, gain_seen=imaged & (fresh.observed == g.UNKNOWN))
        edge = search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution)
        self.assertEqual(len(g.clusters(edge, min_cells=1)), 2)
        state, kept = self.tracker.detect(replace_observed(state, fresh), maybe, POSE, search)
        self.assertEqual([f.frontier_id for f in kept], [name])
        ((_, _, wz),) = state.frontiers
        self.assertGreater(wz, GRID.centre(cut, centre + 4)[1])  # the identity sits on the farther fragment

    def test_edge_below_the_founding_size_founds_nothing_and_never_takes_a_founding_edges_identity(self):
        state, maybe, search = _search(1)
        _, founded = self.tracker.detect(state, maybe, POSE, search)
        self.assertEqual(founded, ())
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        (name,) = [f.frontier_id for f in founded]
        # The edge slides four cells while a separate one-column fragment opens nearer its old middle: the founding
        # edge keeps the identity even though the fragment is scanned first, and the fragment founds nothing.
        fresh, _, search = _search(MIN_FRONTIER_CELLS)
        cut, centre = GRID.cell(0.5, 0)[0], GRID.cell(0, 0)[1]
        maybe = np.zeros(GRID.shape, bool)
        maybe[cut:cut + 2, centre + 4:centre + 4 + MIN_FRONTIER_CELLS] = True
        maybe[cut:cut + 2, centre] = True
        edge = search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution)
        self.assertEqual([len(cells) for cells in g.clusters(edge, min_cells=1)], [3, 8])
        fresh.observed[maybe] = g.UNKNOWN
        _, kept = self.tracker.detect(replace_observed(state, fresh), maybe, POSE, search)
        self.assertEqual([f.frontier_id for f in kept], [name])

    def test_open_frontier_never_promises_nothing(self):
        state, maybe, search = _search(MIN_FRONTIER_CELLS, wall=True)
        _, frontiers = self.tracker.detect(state, maybe, POSE, search)
        self.assertTrue(frontiers)
        self.assertTrue(all(f.status != "open" or f.expected_gain > 0 for f in frontiers))

    def test_gain_behind_an_observed_wall_face_is_not_open_but_a_doorway_stays_open(self):
        # E-R2-1 (implementation/PLAN.md:90). The unseen side is the same in every case; only the observed
        # wall face differs. A face across the whole edge leaves no gain, so the frontier is not open. A face
        # with a doorway in it leaves the rays through the doorway, so the frontier stays open.
        door = int(round(0.3 / GRID.resolution))  # a doorway wider than any robot this grid is used with
        cut = GRID.cell(0.5, 0)[0]
        centre = GRID.cell(0, 0)[1]
        for name, face_columns, expected in (
            ("no face", None, "open"),
            ("wall face", np.ones(GRID.shape[1], bool), "unresolved"),
            ("doorway", ~np.isin(np.arange(GRID.shape[1]), np.arange(centre - door // 2, centre + door // 2 + 1)),
             "open"),
        ):
            with self.subTest(name):
                state, maybe, search = _search(MIN_FRONTIER_CELLS)
                if face_columns is not None:
                    face = np.zeros(GRID.shape, bool)
                    face[cut, face_columns] = True
                    state = replace(state, gain_occluders=(state.observed == g.OCCUPIED) | face)
                _, (frontier,) = self.tracker.detect(state, maybe, POSE, search)
                self.assertEqual(frontier.status, expected)
                self.assertEqual(frontier.expected_gain > 0, expected == "open")

    def test_identity_through_open_masked_reopened_unreachable_and_observed_closed(self):
        # CONSULT 20261214-203855 item 9: one identity through open, wall-face closure, reopening, unreachable and
        # observed closure. Only an observed lip earns observed_closed; the gain mask never does.
        cut = GRID.cell(0.5, 0)[0]
        face = np.zeros(GRID.shape, bool)
        face[cut, :] = True

        def detect(state, maybe, search, *, mask=False):
            if mask:
                state = replace(state, gain_occluders=(state.observed == g.OCCUPIED) | face)
            state, frontiers = self.tracker.detect(state, maybe, POSE, search)
            return state, frontiers, {item.frontier_id: item for item in self.tracker.frontier_closures}

        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (opened,), closures = detect(state, maybe, search)
        name = opened.frontier_id
        self.assertEqual((opened.status, closures), ("open", {}))
        lip = state.frontier_lips[name]
        self.assertTrue(lip)

        fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (masked,), closures = detect(replace_observed(state, fresh), maybe, search, mask=True)
        self.assertEqual((masked.frontier_id, masked.status), (name, "unresolved"))
        self.assertLessEqual(masked.expected_gain, 0)
        self.assertEqual(closures[name].closure_kind, "viewpoints_exhausted")
        self.assertEqual(closures[name].retained_support_cells, len(lip))  # the lip is still unseen

        fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (reopened,), closures = detect(replace_observed(state, fresh), maybe, search)
        self.assertEqual((reopened.frontier_id, reopened.status, closures), (name, "open", {}))
        self.assertGreater(reopened.expected_gain, 0)

        fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
        cut_off = replace(search, distance=np.full(GRID.shape, np.inf))
        state, (unreachable,), closures = detect(replace_observed(state, fresh), maybe, cut_off)
        self.assertEqual((unreachable.frontier_id, unreachable.status), (name, "unreachable"))
        self.assertEqual(closures[name].closure_kind, "unreachable")

        fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (back,), _ = detect(replace_observed(state, fresh), maybe, search)
        self.assertEqual((back.frontier_id, back.status), (name, "open"))

        witness = state.frontier_witness[name]
        self.assertTrue(witness)
        self.assertTrue(set(lip) <= set(witness))  # the fixture's lip cells are themselves unknown

        def gone(observed: str, recorded_lip: tuple[int, ...], recorded_witness: tuple[int, ...] | None = None):
            # The edge leaves the raster. ``observed`` decides which cells were observed: "support" every unknown
            # cell, "lip" only the maybe band, "none" nothing (the gain mask alone).
            fresh, maybe, _ = _search(MIN_FRONTIER_CELLS)
            if observed == "support":
                fresh.observed[fresh.observed == g.UNKNOWN] = g.FREE
            elif observed == "lip":
                fresh.observed[maybe] = g.FREE
            maybe = np.zeros(GRID.shape, bool)
            search = FrontierSearch(fresh.observed != g.OCCUPIED, fresh.observed == g.UNKNOWN,
                                    np.where(fresh.observed != g.OCCUPIED, 0.0, np.inf))
            carried = replace_observed(state, fresh)
            carried = replace(carried, frontier_lips={name: recorded_lip}, frontier_witness={
                name: witness if recorded_witness is None else recorded_witness})
            _, frontiers, closures = detect(carried, maybe, search, mask=True)
            self.assertEqual(frontiers, ())
            return closures[name].closure_kind

        self.assertEqual(gone("support", lip), "observed_closed")
        self.assertEqual(gone("none", lip), "identity_lost")  # mask on, lip unseen
        self.assertEqual(gone("support", ()), "identity_lost")  # no recorded lip: no observation evidence
        # The lip band alone was observed; unknown support recorded behind it is still unknown.
        self.assertEqual(gone("lip", lip), "identity_lost")
        # A lip whose witness was empty when recorded (already-known-only support) proves nothing.
        self.assertEqual(gone("support", lip, ()), "identity_lost")

    def test_lip_witness_holds_the_unknown_support_of_a_known_lip(self):
        # maybe expands unknown cells by the disk radius, so a lip cell can be known floor. Its witness is the
        # unknown cells within that radius; a lip with no unknown cell in reach records an empty witness.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        cut = GRID.cell(0.5, 0)[0]
        state.observed[cut:cut + 2] = g.FREE  # the maybe band is known floor; unknown starts two cells further
        search = replace(search, unknown=state.observed == g.UNKNOWN, support_radius=3 * GRID.resolution)
        state, (frontier,) = self.tracker.detect(state, maybe, POSE, search)
        name = frontier.frontier_id
        lip = state.frontier_lips[name]
        witness = state.frontier_witness[name]
        self.assertTrue(lip)
        self.assertEqual(self.tracker._count_unknown_flat(state, lip), 0)  # the old rule would already close it
        self.assertTrue(witness)
        self.assertTrue(all(state.observed.ravel()[index] == g.UNKNOWN for index in witness))
        self.assertFalse(set(lip) & set(witness))
        far = replace(search, support_radius=0.5 * GRID.resolution)
        state, _ = self.tracker.detect(state, maybe, POSE, far)
        self.assertEqual(state.frontier_witness[name], ())

    def test_gain_skips_floor_already_imaged_at_the_cell_centre_without_occluding(self):
        # Repeated floor: a cell whose centre a scan imaged is not gained again. It never stops a ray, so unseen
        # floor beyond a seen near band still counts, down to a single genuine cell.
        cut = GRID.cell(0.5, 0)[0]
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        _, (full,) = self.tracker.detect(state, maybe, POSE, search)
        self.assertEqual(full.status, "open")
        unknown = state.observed == g.UNKNOWN
        for name, seen, expected in (
            ("all seen", unknown, "unresolved"),
            ("near band seen", unknown & (np.arange(GRID.shape[0]) < cut + 4)[:, None], "open"),
        ):
            with self.subTest(name):
                state, maybe, search = _search(MIN_FRONTIER_CELLS)
                state = replace(state, gain_seen=seen)
                _, (frontier,) = self.tracker.detect(state, maybe, POSE, search)
                self.assertEqual(frontier.status, expected)
                self.assertEqual(frontier.expected_gain > 0, expected == "open")
                self.assertLess(frontier.expected_gain, full.expected_gain)
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        target = GRID.cell(*self.tracker.grid.centre(cut + 6, GRID.cell(0, 0)[1]))
        single = unknown.copy()
        single[target] = False
        state = replace(state, gain_seen=single)
        _, (frontier,) = self.tracker.detect(state, maybe, POSE, search)
        self.assertEqual(frontier.status, "open")
        self.assertAlmostEqual(frontier.expected_gain, np.log(2.0))

    def test_zero_gain_stand_never_displaces_a_positive_edge_middle(self):
        # best_score starts at -1, so a zero score used to replace the positive middle and retire the frontier.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        tracker = self.tracker
        middle_gain = {}
        original = tracker._view_gain

        def gain(state, unknown, point, facing):
            value = original(state, unknown, point, facing)
            if not middle_gain:
                middle_gain["cell"] = point  # the first call values the edge middle
                return value
            return value if point == middle_gain["cell"] else 0.0

        tracker._view_gain = gain
        try:
            _, (frontier,) = tracker.detect(state, maybe, POSE, search)
        finally:
            tracker._view_gain = original
        self.assertEqual(frontier.status, "open")
        self.assertGreater(frontier.expected_gain, 0)
        # Among positive stands the ranking is unchanged: with real gains the chosen view is the same as before.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        _, (ranked,) = tracker.detect(state, maybe, POSE, search)
        self.assertEqual(ranked.status, "open")

    def test_banned_middle_falls_back_to_a_reachable_view_anchored_along_its_reach_path(self):
        # X+0 d428 (runs/fixloop/R2/r2-e0): the middle's approach failed and every reachable standoff that gained
        # lacked a straight segment from a place, so the frontier retired with legal views left.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, z = GRID.centres()
        standable = search.standable.copy()
        standable[(x >= -0.15) & (x <= -0.10) & (np.abs(z) <= 0.4)] = False  # a wall between the places and the edge
        distance = np.where(standable, 0.6 - z, np.inf)  # reach runs up past the wall's end
        search = FrontierSearch(standable, search.unknown, distance)
        robot, side = MapPose(-0.5, 0.0, 0.0), MapPose(-0.5, 0.6, 0.0)

        edge_only = FrontierSearch(standable, search.unknown, np.where(x > 0.45, distance, np.inf))

        def detect(places, sight, previous=None):
            fresh = replace(state, places=places, current="place-0")
            if previous is not None:
                fresh = replace_observed(previous, fresh)
            return self.tracker.detect(fresh, maybe, POSE, sight, tick=1)

        # With a place beside the wall's end the reach path meets a clear segment. With no standoff reachable
        # (only the strip along the edge) the banned middle leaves no sampled view, but a stand on that strip beside
        # the middle, facing it, still gains and its reach path meets the place: it stays open there.
        for places, sight, expected in (({"place-0": robot, "place-1": side}, search, ("open", "place-1")),
                                        ({"place-0": robot}, edge_only, ("open", "place-0"))):
            with self.subTest(places=sorted(places)):
                first, (frontier,) = detect(places, sight)
                name = frontier.frontier_id
                self.assertEqual((frontier.status, frontier.anchor), ("open", "place-0"))  # the unchecked middle
                self.tracker._strike(first, name, stand=True, tick=1)
                after, (frontier,) = detect(places, sight, first)
                self.assertEqual(frontier.status, expected[0])
                if expected[1] is None:
                    self.assertLessEqual(frontier.expected_gain, 0)  # no place on any reach path: retired
                    continue
                self.assertGreater(frontier.expected_gain, 0)
                self.assertEqual(frontier.anchor, expected[1])
                view = after.views[name]
                self.assertFalse(self.tracker._same_view(GRID.cell(view[0], view[1]), view[2], after.failed_views[name]))

    def test_fallback_keeps_a_reachable_view_on_a_production_wavefront(self):
        # The same fallback on the planner's own distance field (grid.wavefront) instead of a hand-made one: after the
        # directly anchored stand and the edge middle fail, a reachable gaining view stays open, anchored at the place
        # its reach path meets.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, z = GRID.centres()
        standable = search.standable.copy()
        standable[(x >= -0.15) & (x <= -0.10) & (z <= 0.4)] = False  # a wall from the far side to a gap at the top
        robot, corner = MapPose(-0.5, 0.0, 0.0), MapPose(-0.5, 0.7, 0.0)
        search = FrontierSearch(standable, search.unknown,
                                g.wavefront(standable, GRID.cell(robot.x, robot.z), GRID.resolution))
        places = {"place-0": robot, "place-1": corner}
        fresh = replace(state, places=places, current="place-0")
        after, (frontier,) = self.tracker.detect(fresh, maybe, POSE, search, tick=1)
        name = frontier.frontier_id
        for _ in range(2):  # the directly anchored stand fails, then the edge middle (anchored at the current place)
            self.tracker._strike(after, name, stand=True, tick=1)
            after, (frontier,) = self.tracker.detect(replace_observed(after, fresh), maybe, POSE, search, tick=1)
        self.assertEqual(len(after.failed_views[name]), 2)
        self.assertEqual((frontier.status, frontier.anchor), ("open", "place-1"))
        self.assertGreater(frontier.expected_gain, 0)
        view = after.views[name]
        self.assertTrue(np.isfinite(search.distance[GRID.cell(view[0], view[1])]))
        self.assertFalse(self.tracker._same_view(GRID.cell(view[0], view[1]), view[2], after.failed_views[name]))

    def test_a_higher_ranked_view_whose_reach_path_stalls_does_not_hide_a_lower_ranked_viable_one(self):
        # Every stand lacks a straight segment from the only place. Stands beside the upper half of the edge sit on a
        # plateau of the reach field, so they score higher but their reach path stalls; stands beside the lower part
        # descend to where the place sees them. With the banned middle, the lower-ranked view must be kept.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, z = GRID.centres()
        standable = search.standable.copy()
        standable[(x >= -0.15) & (x <= -0.10) & (z >= -0.4)] = False  # the place sees past the wall only below it
        middle_z = GRID.centre(*GRID.cell(0.5, 0.0))[1] + MIN_FRONTIER_CELLS * GRID.resolution / 2
        plateau = (x > 0.2) & (z >= middle_z - GRID.resolution)
        distance = np.where(standable, np.where(plateau, 0.3, 2.0 + z), np.inf)
        search = FrontierSearch(standable, search.unknown, distance)
        places = {"place-1": MapPose(-0.5, -0.7, 0.0)}
        fresh = replace(state, places=places, current="place-1")
        first, (frontier,) = self.tracker.detect(fresh, maybe, POSE, search, tick=1)
        name = frontier.frontier_id
        self.assertEqual((frontier.status, frontier.anchor), ("open", "place-1"))  # the unchecked middle
        self.tracker._strike(first, name, stand=True, tick=1)
        after, (frontier,) = self.tracker.detect(replace_observed(first, fresh), maybe, POSE, search, tick=1)
        self.assertEqual((frontier.status, frontier.anchor), ("open", "place-1"))
        self.assertGreater(frontier.expected_gain, 0)
        view = after.views[name]
        self.assertFalse(plateau[GRID.cell(view[0], view[1])])  # the viable lower-ranked view, not a stalled one

    def test_edge_with_every_sampled_stand_banned_or_unreachable_offers_a_stand_around_it_before_retiring(self):
        # Behind the edge (where the standoffs fall) the floor is not standable; only a two-cell strip along the
        # edge and the floor to either side are. Once the edge middle is banned, no sampled stand is reachable and
        # unbanned. A stand beside the middle at a standoff, facing it, still sees past the edge, so the frontier
        # stays open there. Banning stands keeps going until the stand budget retires it as viewpoints_exhausted.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, z = GRID.centres()
        cut = GRID.cell(0.5, 0)[0]
        edge_z = GRID.centre(*GRID.cell(0.5, 0))[1] + MIN_FRONTIER_CELLS * GRID.resolution / 2
        standable = search.standable.copy()
        standable[(np.arange(GRID.shape[0])[:, None] < cut - 2) & (np.abs(z - edge_z) < 0.1)] = False
        distance = np.where(standable, np.hypot(x, z), np.inf)
        search = FrontierSearch(standable, search.unknown, distance)
        fresh = replace(state, places={"place-0": MapPose(-0.5, -0.5, 0.0)}, current="place-0")
        first, (frontier,) = self.tracker.detect(fresh, maybe, POSE, search, tick=1)
        name = frontier.frontier_id
        middle = GRID.cell(*first.views[name][:2])
        self.assertTrue(standable[middle])  # with every standoff off the floor, the view is the edge middle
        self.tracker._strike(first, name, stand=True, tick=1)
        after, (frontier,) = self.tracker.detect(replace_observed(first, fresh), maybe, POSE, search, tick=1)
        self.assertEqual(frontier.status, "open")
        self.assertGreater(frontier.expected_gain, 0)
        view = after.views[name]
        stand = GRID.cell(view[0], view[1])
        self.assertTrue(np.isfinite(distance[stand]))
        self.assertFalse(self.tracker._same_view(stand, view[2], after.failed_views[name]))
        self.assertGreaterEqual(abs(view[1] - edge_z), 0.1)  # beside the edge, not behind it
        strikes = 1
        while frontier.status == "open":
            strikes += 1
            self.assertLessEqual(strikes, MAX_STAND_CELLS)
            self.tracker._strike(after, name, stand=True, tick=1)
            after, (frontier,) = self.tracker.detect(replace_observed(after, fresh), maybe, POSE, search, tick=1)
        self.assertEqual(frontier.status, "unresolved")
        kinds = [item.closure_kind for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertIn("viewpoints_exhausted", kinds)

    def test_edge_whose_sampled_stands_all_gain_nothing_is_offered_a_ring_stand_that_gains_before_retiring(self):
        # R2 r9 (T1b): every sampled stand is reachable and unbanned but gains nothing. A ring stand that is not
        # also a sampled stand still gains, so the edge stays open there; with the ring blind too it retires.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        fresh = replace(state, places={"place-0": MapPose(-0.5, -0.5, 0.0)}, current="place-0")
        first, (frontier,) = self.tracker.detect(fresh, maybe, POSE, search, tick=1)
        name = frontier.frontier_id
        edge = g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution) & search.standable
        (cells,) = g.clusters(edge, min_cells=MIN_FRONTIER_CELLS)
        middle = _edge_middle(cells, search.distance)
        sampled = {point for point, _ in self.tracker._viewpoint_candidates(middle, cells, POSE, search.unknown)}
        ring_only = [point for point, _ in self.tracker._ring_candidates(middle)
                     if point not in sampled and np.isfinite(search.distance[point])]
        self.assertTrue(ring_only)
        seeing = {ring_only[0]}

        def gain(_state, _unknown, point, _facing):
            return 1.0 if point in seeing else 0.0

        with patch.object(self.tracker, "_view_gain", side_effect=gain):
            after, (frontier,) = self.tracker.detect(replace_observed(first, fresh), maybe, POSE, search, tick=1)
        self.assertEqual((frontier.status, frontier.expected_gain), ("open", 1.0))
        self.assertEqual(GRID.cell(*after.views[name][:2]), ring_only[0])
        seeing.clear()
        with patch.object(self.tracker, "_view_gain", side_effect=gain):
            _, (frontier,) = self.tracker.detect(replace_observed(after, fresh), maybe, POSE, search, tick=1)
        self.assertEqual(frontier.status, "unresolved")
        kinds = [item.closure_kind for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertIn("viewpoints_exhausted", kinds)

    def test_edge_whose_only_standable_cell_is_its_banned_middle_retires_at_once(self):
        # Control for the ring: the same edge, but only its middle cell stays standable, so no sampled or ring
        # stand exists. One approach failure there leaves no alternative, and the edge retires at that strike.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, z = GRID.centres()
        cut = GRID.cell(0.5, 0)[0]
        edge_z = GRID.centre(*GRID.cell(0.5, 0))[1] + MIN_FRONTIER_CELLS * GRID.resolution / 2
        standable = search.standable.copy()
        standable[(np.arange(GRID.shape[0])[:, None] < cut - 2) & (np.abs(z - edge_z) < 0.1)] = False
        distance = np.where(standable, np.hypot(x, z), np.inf)
        fresh = replace(state, places={"place-0": MapPose(-0.5, -0.5, 0.0)}, current="place-0")
        first, (frontier,) = self.tracker.detect(fresh, maybe, POSE, FrontierSearch(standable, search.unknown, distance),
                                                 tick=1)
        name = frontier.frontier_id
        middle = GRID.cell(*first.views[name][:2])
        # Keep only the edge strip itself (it is shorter than the first standoff), so the middle is the only stand.
        strip = standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution) & self._near(middle, 0.1)
        lonely = FrontierSearch(strip, search.unknown, np.where(strip, distance, np.inf))
        before, (frontier,) = self.tracker.detect(replace_observed(first, fresh), maybe, POSE, lonely, tick=1)
        self.assertEqual((frontier.status, GRID.cell(*before.views[name][:2])), ("open", middle))
        # The public path: the mission abandons the target after an approach that never arrived.
        mission = Mission(frame_index=1, phase="explore", active_plugin=None, target=name, serving=None, eps=0.0,
                          creep_speed=0.0, abandoned=name, abandon_kind="approach")
        before = self.tracker.count_failed_approaches(before, UnderstandingInputs(1, 0, None, None, None, mission, None))
        self.assertEqual(len(before.failed_views[name]), 1)
        after, found = self.tracker.detect(replace_observed(before, fresh), maybe, POSE, lonely, tick=1)
        self.assertTrue(all(item.frontier_id != name or item.status != "open" for item in found))
        kinds = [item.closure_kind for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertIn("viewpoints_exhausted", kinds)

    @staticmethod
    def _near(cell, radius):
        x, z = GRID.centres()
        cx, cz = GRID.centre(*cell)
        return np.hypot(x - cx, z - cz) < radius

    def test_failed_views_are_never_offered_again_and_exhaustion_is_not_open(self):
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (frontier,) = self.tracker.detect(state, maybe, POSE, search)
        name = frontier.frontier_id
        # Three facing bans are not the retirement. The frontier stays open while a positive-gain view remains.
        for failures in (1, 2, 3):
            self.tracker._strike(state, name, stand=False, tick=failures)
            fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
            state, (frontier,) = self.tracker.detect(replace_observed(state, fresh), maybe, POSE, search, tick=failures)
            self.assertEqual((frontier.frontier_id, frontier.failed_attempts), (name, failures))
            self.assertEqual(len(state.failed_views[name]), failures)
            view = state.views[name]
            self.assertFalse(self.tracker._same_view(GRID.cell(view[0], view[1]), view[2], state.failed_views[name]))
            self.assertTrue(frontier.status != "open" or frontier.expected_gain > 0)
        self.assertEqual(frontier.status, "open")
        self.assertGreater(frontier.expected_gain, 0)
        # Approach failures ban the stand cell. The stand budget is the candidate geometry, and
        # filling it retires the frontier even though unknown cells remain.
        failures = 3
        while frontier.status == "open":
            failures += 1
            self.assertLessEqual(failures, 3 + MAX_STAND_CELLS)
            self.tracker._strike(state, name, stand=True, tick=failures)
            fresh, maybe, search = _search(MIN_FRONTIER_CELLS)
            state, (frontier,) = self.tracker.detect(replace_observed(state, fresh), maybe, POSE, search, tick=failures)
            self.assertTrue(frontier.status != "open" or frontier.expected_gain > 0)
        self.assertEqual(frontier.status, "unresolved")
        self.assertLessEqual(frontier.expected_gain, 0)
        kinds = [item.closure_kind for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertIn("viewpoints_exhausted", kinds)


def replace_observed(previous: MapState, current: MapState) -> MapState:
    """The next raster, carrying the identities and approach history the previous detection left."""
    return replace(current, frontiers=previous.frontiers, next_frontier=previous.next_frontier, failed=previous.failed,
                   views=previous.views, failed_views=previous.failed_views,
                   frontier_lips=previous.frontier_lips, frontier_status=previous.frontier_status,
                   frontier_unbanned=previous.frontier_unbanned, last_frontier_closures=previous.last_frontier_closures)


if __name__ == "__main__":
    unittest.main()
