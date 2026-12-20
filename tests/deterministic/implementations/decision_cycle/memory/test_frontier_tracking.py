"""Check frontier identity hysteresis and that an open frontier always promises a view."""

import math
import unittest
from dataclasses import replace

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import frontiers as frontiers_module
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import (
    MAX_STAND_CELLS, MIN_FRONTIER_CELLS, FrontierSearch, FrontierTracker, _Viewpoint,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.state import MapPose, MapState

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

    def test_frontier_ends_below_the_founding_size(self):
        # Keeping shrunken frontiers kept wall slivers alive: with it, every room was at least 80% seen in 30 of 48
        # runs; without it, in 36 (runtime/consult/node2-gate-n2-keep6.txt).
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, founded = self.tracker.detect(state, maybe, POSE, search)
        self.assertEqual(len(founded), 1)
        shrunk, maybe, search = _search(1)  # two cells
        _, kept = self.tracker.detect(replace_observed(state, shrunk), maybe, POSE, search)
        self.assertEqual(kept, ())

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

    def test_a_view_gains_for_an_edge_only_what_it_does_not_first_see_through_another_edge(self):
        # V3+0 frontier-14 (102 targeted decisions d1817-2142) and X+1 frontier-8 stayed open on unseen cells every ray
        # reached through another edge's lip first (runs/fixloop/R2/r23-e10/probe/attr-ctl-*/summary.txt). r22 dropped
        # every cell not reached through the edge's own lip; at V3+0 d71 that also dropped the cells frontier-14 saw
        # through no lip at all (`"none": 58`), and the robot went home past a room (r22-e10 V3+0 d684).
        # Here an observed face covers the edge's lip. With the floor beside it behind another edge's lip the covered
        # edge gains nothing and is not open, while the other edge stays open. With the floor beside it behind no
        # lip, the covered edge keeps those cells and stays open. A gap in the face over the lip keeps it open.
        width = MIN_FRONTIER_CELLS
        cut = GRID.cell(0.5, 0)[0]
        centre = GRID.cell(0, 0)[1]
        columns = np.arange(GRID.shape[1])
        covered = (columns >= centre - 2) & (columns < centre + width + 2)
        wide = (columns >= centre - 4) & (columns < centre + width + 4)
        gap = (columns >= centre + 2) & (columns < centre + 4)
        for name, face_columns, other, expected in (
            ("lip covered, beside it another edge", wide, ~wide, "unresolved"),
            ("lip covered, beside it no edge", covered, None, "open"),
            ("gap over the lip", covered & ~gap, None, "open"),
        ):
            with self.subTest(name):
                state, maybe, search = _search(width)
                if other is not None:
                    maybe[cut:cut + 2, other] = True
                face = np.zeros(GRID.shape, bool)
                face[cut, face_columns] = True
                state = replace(state, gain_occluders=(state.observed == g.OCCUPIED) | face)
                after, frontiers = self.tracker.detect(state, maybe, POSE, search)
                mine = cut * GRID.shape[1] + centre
                (frontier,) = [f for f in frontiers if mine in after.frontier_lips[f.frontier_id]]
                self.assertEqual(frontier.status, expected)
                self.assertEqual(frontier.expected_gain > 0, expected == "open")
                others = [f for f in frontiers if f is not frontier]
                self.assertEqual(len(others), 0 if other is None else 2)  # one edge either side of the face
                self.assertTrue(all(f.status == "open" and f.expected_gain > 0 for f in others))
                x, z, facing = after.views[frontier.frontier_id]
                unrestricted = self.tracker._view_gain(after, search.unknown, GRID.cell(x, z), facing)
                self.assertGreater(unrestricted, 0)  # the unseen floor beside the lip is in view either way

    def test_lip_restricted_gain_counts_only_cells_on_rays_that_entered_the_lip(self):
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        stand = GRID.cell(0.0, 0.0)
        tracker = self.tracker
        entry = tracker._trace(state, stand, 0.0, store=True)
        self.assertEqual(len(entry), 6)
        ray_cells, far_from = entry[4], int(entry[5][0])
        self.assertTrue(np.array_equal(np.unique(ray_cells[:, far_from:][ray_cells[:, far_from:] >= 0]),
                                       np.unique(entry[0])))
        lip = np.flatnonzero(maybe.ravel())
        opening = tracker._opening(state, tuple(int(v) for v in lip))
        assert opening is not None
        through = tracker._view_gain(state, search.unknown, stand, 0.0, opening=opening)
        whole = tracker._view_gain(state, search.unknown, stand, 0.0)
        self.assertGreater(through, 0)
        self.assertLess(through, whole)
        # A lip the view never reaches (behind the stand) earns it nothing; an empty lip leaves the gain unrestricted.
        behind = np.zeros(GRID.shape, bool)
        behind[GRID.cell(-1.0, 0.0)] = True
        self.assertEqual(tracker._view_gain(state, search.unknown, stand, 0.0, opening=behind.ravel()), 0.0)
        self.assertIsNone(tracker._opening(state, ()))

    def test_first_lip_rule_drops_only_cells_first_reached_through_another_lip(self):
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import _Opening

        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        stand, tracker = GRID.cell(0.0, 0.0), self.tracker
        cut = GRID.cell(0.5, 0)[0]
        own = maybe.ravel().copy()
        whole = tracker._view_gain(state, search.unknown, stand, 0.0)
        strict = tracker._view_gain(state, search.unknown, stand, 0.0, opening=own)
        # No other lip: nothing is claimed elsewhere, so the view keeps every cell (r22's mask kept only `strict`).
        alone = tracker._view_gain(state, search.unknown, stand, 0.0, opening=_Opening(own, np.zeros_like(own)))
        self.assertEqual(alone, whole)
        self.assertLess(strict, whole)
        # Every other cell on the cut is another edge's lip: a ray reaches unseen floor through it or through this lip.
        row = np.zeros(GRID.shape, bool)
        row[cut:cut + 2, :] = True
        foreign = row.ravel() & ~own
        self.assertEqual(tracker._view_gain(state, search.unknown, stand, 0.0, opening=_Opening(own, foreign)), strict)

    def test_first_lip_credit_follows_the_first_lip_each_ray_enters(self):
        # incomplete-r23 item 2: ray [0, 1, 2, 3], far from sample 1, foreign lip at cell 1 and own lip at cell 2.
        # 1952af53 credited [2, 3]: entering its own lip after a foreign one restored the credit.
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.frontiers import (
            _first_lip,
            _Opening,
        )

        def credit(rays, own, foreign, far_from=1, size=8):
            own_mask, foreign_mask = np.zeros(size, bool), np.zeros(size, bool)
            own_mask[list(own)], foreign_mask[list(foreign)] = True, True
            entry = (None, None, None, None, np.array(rays, dtype=np.intp), np.array([far_from], dtype=np.intp))
            return _first_lip(entry, _Opening(own_mask, foreign_mask)).tolist()

        self.assertEqual(credit([[0, 1, 2, 3]], own=[2], foreign=[1]), [])  # foreign first
        self.assertEqual(credit([[0, 1, 2, 3]], own=[1], foreign=[2]), [1, 2, 3])  # own first: the ray is this edge's
        self.assertEqual(credit([[0, 1, 2, 3]], own=[2], foreign=[2]), [1, 2, 3])  # one sample in both: own
        self.assertEqual(credit([[0, 1, 2, 3]], own=[], foreign=[]), [1, 2, 3])  # no lip: unclaimed, kept
        self.assertEqual(credit([[0, 1, -1, -1]], own=[], foreign=[]), [1])  # stopped samples are never cells
        self.assertEqual(credit([[0, 1, 2, -1]], own=[], foreign=[0], far_from=1), [])  # a near foreign lip counts
        # Two rays reach cell 3: one through the foreign lip, one through no lip. Any crediting ray keeps the cell.
        self.assertEqual(credit([[0, 1, 3, -1], [0, 4, 3, -1]], own=[], foreign=[1]), [3, 4])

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

        def gain(state, unknown, point, facing, **opening):
            value = original(state, unknown, point, facing, **opening)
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

    def test_an_edge_the_disk_cannot_reach_stays_open_while_a_reachable_stand_sees_into_it(self):
        # S2+1 (runs/fixloop/R2/r18-e8/probe/reach-S2s1): the edge middle sat past a gap the disk could not cross while
        # its chosen view was reachable with gain; the frontier was published unreachable and the room never seen.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        x, _ = GRID.centres()
        gap = x >= 0.5 - 4 * GRID.resolution  # the last cells before the unseen floor cannot be reached
        blocked = replace(search, distance=np.where(gap, np.inf, search.distance))
        _state, (frontier,) = self.tracker.detect(state, maybe, POSE, blocked)
        self.assertEqual(frontier.status, "open")
        self.assertGreater(frontier.expected_gain, 0)
        self.assertTrue(math.isfinite(frontier.reach_cost))
        stand = GRID.cell(*_state.views[frontier.frontier_id][:2])
        self.assertTrue(np.isfinite(blocked.distance[stand]))

    def test_an_arrival_strike_bans_its_facing_without_lowering_any_other_view(self):
        # d84ae2e9 cut every view's credit by range after an arrival; recorded cells were later imaged from as far or
        # farther (runs/fixloop/R2/r21-e9/probe/fov-summary.txt) and P2+0 d45 lost 478.27 -> 390.94 on frontier-14.
        state, _, search = _search(MIN_FRONTIER_CELLS)
        stand, other = GRID.cell(0.0, 0.0), GRID.cell(0.0, 0.1)
        gain = self.tracker._view_gain
        before = gain(state, search.unknown, stand, 0.1), gain(state, search.unknown, other, 0.0)
        state.views["frontier-1"] = (*GRID.centre(*stand), 0.0)
        self.tracker._strike(state, "frontier-1", stand=False)
        self.assertTrue(self.tracker._same_view(stand, 0.0, state.failed_views["frontier-1"]))
        self.assertEqual((gain(state, search.unknown, stand, 0.1), gain(state, search.unknown, other, 0.0)), before)

    def test_edge_whose_reachable_sampled_stands_all_gain_nothing_offers_a_stand_around_it_before_retiring(self):
        # S2+1 (runs/fixloop/R2/r19-e8/probe/view-S2s1): three reachable, unbanned sampled stands gained nothing, so the
        # ring was never offered and the edge retired with 1276 unseen cells while ring stands would have gained.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        cells = np.argwhere(search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution))
        middle = tuple(int(v) for v in cells[len(cells) // 2])
        sampled = {point for point, _ in self.tracker._viewpoint_candidates(middle, cells, POSE, search.unknown)}
        ring = {point for point, _ in self.tracker._ring_candidates(middle)} - sampled - {middle}
        self.assertTrue(any(np.isfinite(search.distance[point]) for point in sampled))
        self.tracker._view_gain = lambda _state, _unknown, point, _facing, **_opening: 10.0 if point in ring else 0.0
        self.tracker._straight_anchor = lambda *_args: "place-0"
        view = self.tracker._viewpoint(state, middle, cells, POSE, search=search)
        self.assertGreater(view.gain, 0)
        self.assertIn(view.cell, ring)

    def test_edge_with_every_sampled_stand_banned_or_unreachable_offers_a_stand_around_it_before_retiring(self):
        # Behind the edge (where the standoffs fall) the floor is not standable; only a two-cell strip along the
        # edge and the floor to either side are. Once the edge middle is banned, no sampled stand is reachable and
        # unbanned. A stand beside the middle at a standoff, facing it, still sees past the edge, so the frontier
        # stays open there. Banning stands keeps going until the stand budget retires it. Stands that would still
        # gain remain, so the closure is attempt_horizon with a measured unbanned count, not viewpoints_exhausted.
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
        closures = [item for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertEqual([item.closure_kind for item in closures], ["attempt_horizon"])
        self.assertGreater(closures[0].unbanned_candidates, 0)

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
        # The budget, not the geometry, retired it: positive unbanned candidates are measured and reported.
        closures = [item for item in self.tracker.frontier_closures if item.frontier_id == name]
        self.assertEqual([item.closure_kind for item in closures], ["attempt_horizon"])
        self.assertGreater(closures[0].unbanned_candidates, 0)

    def test_stand_budget_measures_remaining_offers_without_scoring_or_caching(self):
        # runs/fixloop/R2/r25-e11/probe/base-C2s1: at d1130 frontier-34 retired with unbanned_candidates 0 from the
        # stand-count shortcut while 7 unbanned positive candidates remained. The shortcut keeps its zero gain and
        # stand view, counts the offers without filling the ray cache, and says exhausted only when none gains.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (frontier,) = self.tracker.detect(state, maybe, POSE, search, tick=1)
        name = frontier.frontier_id
        cells = np.argwhere(search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution))
        middle = GRID.cell(*state.views[name][:2])
        far = tuple((50.0 + k, 50.0, math.nan) for k in range(MAX_STAND_CELLS))  # stand bans nowhere near a stand
        cached = dict(state.view_rays)
        capped = self.tracker._viewpoint(state, middle, cells, POSE, search=search, failed=far, tick=1)
        self.assertEqual((capped.cell, capped.gain), (middle, 0.0))
        self.assertGreater(capped.remaining, 0)
        self.assertGreaterEqual(capped.unbanned, capped.remaining)
        self.assertEqual(state.view_rays.keys(), cached.keys())
        blind = FrontierSearch(search.standable, np.zeros_like(search.unknown), search.distance)
        exhausted = self.tracker._viewpoint(state, middle, cells, POSE, search=blind, failed=far, tick=1)
        self.assertEqual((exhausted.gain, exhausted.remaining), (0.0, 0))
        self.assertGreater(exhausted.unbanned, 0)

    def test_stand_budget_counts_distinct_actionable_offers_not_finite_distance(self):
        # runs/fixloop/R2/r25-e11/probe/base-C2s1/dump/offers.jsonl:298 counted 7 positive offers by finite distance.
        # A positive offer with no straight anchor and no reach path meeting one cannot be issued, an inaccessible
        # middle is not offered, and a stand sampled twice (primary and ring) is one offer.
        state, maybe, search = _search(MIN_FRONTIER_CELLS)
        state, (frontier,) = self.tracker.detect(state, maybe, POSE, search, tick=1)
        cells = np.argwhere(search.standable & g.within_radius(maybe, 1.5 * GRID.resolution, GRID.resolution))
        middle = GRID.cell(*state.views[frontier.frontier_id][:2])
        far = tuple((50.0 + k, 50.0, math.nan) for k in range(MAX_STAND_CELLS))
        distance = search.distance.copy()
        distance[middle] = np.inf
        closed = FrontierSearch(search.standable, search.unknown, distance)
        offers = {(point, float(f)) for point, f in (
            *self.tracker._viewpoint_candidates(middle, cells, POSE, search.unknown),
            *self.tracker._ring_candidates(middle)) if np.isfinite(distance[point])}
        anchored = self.tracker._viewpoint(state, middle, cells, POSE, search=closed, failed=far, tick=1)
        self.assertEqual(anchored.unbanned, len(offers))
        self.assertGreater(anchored.remaining, 0)
        stranded = self.tracker._viewpoint(state, middle, cells, POSE, search=closed, standable_places=[],
                                           failed=far, tick=1)
        self.assertEqual((stranded.gain, stranded.remaining, stranded.unbanned), (0.0, 0, len(offers)))
        frontier_view = replace(stranded, remaining=0)
        self.assertEqual(frontiers_module._exhausted_kind(frontier_view), "viewpoints_exhausted")
        self.assertEqual(frontiers_module._exhausted_kind(anchored), "attempt_horizon")


class ViewTraceCacheTests(unittest.TestCase):
    """A cached view trace is the trace a fresh call would make at the requested origin and facing."""

    def setUp(self):
        self.tracker = FrontierTracker(GRID, POSE, g.GridView(1.6, 0.12, 3.0, facing_step=0.05),
                                       full_speed=1, turn_radius=0.3)
        self.state, _, _ = _search(MIN_FRONTIER_CELLS, wall=True)
        self.point = GRID.cell(0, 0)

    def _fresh(self, facing: float, x: float, z: float) -> set[int]:
        trace = g.visible_floor_trace(GRID, self.state.occluders(), self.tracker.gain_view, x=x, z=z,
                                      heading=facing, crossing=True)
        return set(trace[0].tolist())

    def test_two_facings_in_one_facing_step_each_get_their_own_trace_in_either_fill_order(self):
        x, z = GRID.centre(*self.point)
        first, second = 0.0, 0.02  # round(facing / 0.05) is 0 for both
        self.assertNotEqual(self._fresh(first, x, z), self._fresh(second, x, z))
        for order in ((first, second), (second, first)):
            state = replace(self.state, view_rays={})
            for facing in order:
                traced = self.tracker._trace(state, self.point, facing, store=True)
                self.assertEqual(set(traced[0].tolist()), self._fresh(facing, x, z), (order, facing))

    def test_an_off_centre_origin_neither_reads_nor_fills_the_cache(self):
        x, z = GRID.centre(*self.point)
        off = x + 0.4 * GRID.resolution, z + 0.4 * GRID.resolution
        self.assertNotEqual(self._fresh(0.0, *off), self._fresh(0.0, x, z))
        state = replace(self.state, view_rays={})
        self.tracker._trace(state, self.point, 0.0, store=True)
        traced = self.tracker._trace(state, self.point, 0.0, store=True, x=off[0], z=off[1])
        self.assertEqual(set(traced[0].tolist()), self._fresh(0.0, *off))
        self.assertEqual(len(state.view_rays), 1)


class ViewRankingTests(unittest.TestCase):
    """Candidate views are charged the turn onto the way there and the turn left on arrival."""

    def _best(self, candidates):
        tracker = FrontierTracker(GRID, POSE, g.GridView(1.6, 0.12, 3.0), full_speed=1, turn_radius=0.3)
        state, _, _ = _search(MIN_FRONTIER_CELLS)
        distance = np.full(GRID.shape, np.inf)
        for cell, _facing in candidates:
            distance[cell] = 1.0  # equally far by path, all beyond one turn radius
        search = FrontierSearch(np.ones(GRID.shape, bool), np.zeros(GRID.shape, bool), distance)
        # Equal gain and anchoring isolate the turn term. The robot faces +x (heading 0).
        tracker._view_gain = lambda *_args, **_opening: 10.0
        tracker._straight_anchor = lambda *_args: "place-0"
        best, _ = tracker._best_view(state, iter(candidates), pose=POSE, search=search, place_items=[("place-0", POSE)],
                                     failed=(), best=_Viewpoint(GRID.cell(0, 0), "", 0.0, 0.0), unbanned=0)
        return tracker, best

    def test_a_far_view_behind_is_charged_the_turn_onto_the_way_there(self):
        # Behind, facing along the way there: no turn on arrival but a half turn to set off. Ahead, half a radian off.
        behind, ahead = GRID.cell(-1.0, 0.0), GRID.cell(1.0, 0.0)
        tracker, best = self._best([(behind, math.pi), (ahead, 0.5)])
        self.assertEqual(best.cell, ahead)
        # Cell centres sit up to half a cell off the axis, so the bearing is exact only to grid precision.
        self.assertAlmostEqual(tracker._arrival_turn(POSE, behind, math.pi, 1.0), 0.0, delta=0.6 * GRID.resolution)
        self.assertAlmostEqual(tracker._departure_turn(POSE, behind, 1.0), 0.3 * math.pi, delta=0.6 * GRID.resolution)
        self.assertAlmostEqual(tracker._arrival_turn(POSE, ahead, 0.5, 1.0), 0.15, delta=0.6 * GRID.resolution)
        self.assertAlmostEqual(tracker._departure_turn(POSE, ahead, 1.0), 0.0, delta=0.6 * GRID.resolution)

    def test_a_far_view_is_charged_the_turn_on_arrival_not_only_the_current_heading(self):
        # Aside, facing the current heading: no net change of heading, yet a quarter turn out and a quarter turn back.
        aside, ahead = GRID.cell(0.0, 1.0), GRID.cell(1.0, 0.0)
        _tracker, best = self._best([(aside, 0.0), (ahead, 1.0)])
        self.assertEqual(best.cell, ahead)

    def test_a_view_within_one_turn_radius_is_charged_the_turn_from_the_current_heading(self):
        tracker = FrontierTracker(GRID, POSE, g.GridView(1.6, 0.12, 3.0), full_speed=1, turn_radius=0.3)
        near = GRID.cell(-0.1, 0.0)
        self.assertAlmostEqual(tracker._arrival_turn(POSE, near, math.pi / 2, 0.1), 0.3 * math.pi / 2, places=6)


def replace_observed(previous: MapState, current: MapState) -> MapState:
    """The next raster, carrying the identities and approach history the previous detection left."""
    return replace(current, frontiers=previous.frontiers, next_frontier=previous.next_frontier, failed=previous.failed,
                   views=previous.views, failed_views=previous.failed_views,
                   frontier_lips=previous.frontier_lips, frontier_status=previous.frontier_status,
                   frontier_unbanned=previous.frontier_unbanned, last_frontier_closures=previous.last_frontier_closures)


if __name__ == "__main__":
    unittest.main()
