"""Exercise map derivation using only cell masks and an estimated pose."""

from dataclasses import replace
from math import pi
import unittest

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import (
    FloorGrid,
    GridView,
    OCCUPIED,
    UNKNOWN,
    visible_cells,
    visible_floor_trace,
    wavefront,
    within_radius,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import MapPipeline, MapPose
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission, RecoveryOutcome


class MappingTests(unittest.TestCase):
    def setUp(self):
        self.grid = FloorGrid(5, 5)
        self.origin = MapPose(0, 0, 0)
        self.pipeline = MapPipeline(self.grid, self.origin, view=GridView(pi / 2, 0.22, 3.0),
                                    full_speed=2.0, radius=0.18, turn_radius=0.6)
        xs, zs = self.grid.centres()
        self.floor = (xs >= -0.3) & (xs < 1.4) & (abs(zs) < 1)
        self.wall = (xs >= 1.4) & (xs < 1.5) & (abs(zs) < 1)

    def update(self, state=None, *, pose=None, footprint=None, tick=1, mission=None, recovery=None):
        pose = self.origin if pose is None else pose
        footprint = self.pipeline.certified_footprint((pose,)) if footprint is None else footprint
        inputs = UnderstandingInputs(tick, tick * 100, None, None, None, mission, recovery)
        return self.pipeline.update(state, pose, inputs, free=self.floor, occupied=self.wall, footprint_clear=footprint)

    def test_envelope_uses_certified_footprint_then_stops_at_seen_wall(self):
        xs, _ = self.grid.centres()
        self.floor &= xs >= 0.22
        state, initial = self.update()
        forward = initial.envelope.bearings.index(0.0)
        rear = initial.envelope.bearings.index(-pi)
        self.assertEqual(initial.envelope.provenance[forward], "abstain")
        self.assertTrue(any(need.bearing == 0 for need in initial.needs))
        self.assertEqual(state.observed[self.grid.cell(0, 0)], UNKNOWN)
        self.assertTrue(state.footprint_clear[self.grid.cell(0, 0)])
        self.assertFalse(state.footprint_clear[self.grid.cell(0.17, 0)])
        poses = tuple(MapPose(step / 10, 0, 0) for step in range(1, 8))
        self.floor |= self.wall
        footprint = self.pipeline.certified_footprint(poses) | self.wall
        state, mapped = self.update(state, tick=2, pose=poses[-1], footprint=footprint)
        self.assertEqual(state.observed[self.grid.cell(1.42, 0)], OCCUPIED)
        self.assertEqual(mapped.envelope.provenance[forward], "parallax_verified")
        self.assertEqual(mapped.envelope.provenance[rear], "abstain")
        self.assertLess(mapped.envelope.tau[forward], (1.45 - 0.7 - 0.18) / 2)
        self.assertEqual(mapped.graph.current_place, "place-1")
        self.assertAlmostEqual(mapped.graph.places[1].x, 0.35)
        self.assertEqual(mapped.graph.portals[0].places, ("place-0", "place-1"))

    def test_wavefront_measures_travel_and_leaves_separated_floor_unreachable(self):
        free = np.ones((7, 7), bool)
        free[5, :] = False
        distance = wavefront(free, (0, 0), resolution=0.25)
        self.assertEqual(distance[0, 0], 0)
        self.assertEqual(distance[4, 0], 1.0)
        self.assertEqual(distance[2, 2], 0.75)
        self.assertTrue(np.isinf(distance[6]).all())
        self.assertTrue(np.isinf(wavefront(free, (5, 0))).all())

    def test_default_floor_trace_preserves_visible_cell_sampling(self):
        view = GridView(pi / 2, 0.22, 3.0)
        for x, z, heading in ((0.0, 0.0, 0.2), (0.6, 0.75, -0.4)):
            with self.subTest(x=x, z=z, heading=heading):
                floor, _ = visible_cells(self.grid, self.wall, view, x=x, z=z, heading=heading)
                seen, _, _ = visible_floor_trace(self.grid, self.wall, view, x=x, z=z, heading=heading)
                np.testing.assert_array_equal(seen, np.flatnonzero(floor))

    def test_frontier_matching_and_facing_scale_with_full_speed(self):
        metres = self.pipeline
        tau = MapPipeline(
            FloorGrid(self.grid.columns / 2, self.grid.rows / 2, self.grid.resolution / 2),
            self.origin, view=GridView(pi / 2, 0.11, 1.5),
            full_speed=1.0, radius=0.09, turn_radius=0.3,
        )
        state, _ = self.update()
        old_edge = ("existing-frontier", 0, 0)
        _, metre_id = metres.frontiers._identity(state, [old_edge], 0.39, 0)
        _, tau_id = tau.frontiers._identity(state, [old_edge], 0.195, 0)
        self.assertEqual(metre_id, tau_id)
        self.assertNotEqual(metre_id, old_edge[0])

        edge = self.grid.cell(0, 0)
        unknown = np.zeros(self.grid.shape, bool)
        unknown[edge[0], edge[1] + 6] = True
        unknown[edge[0] + 14, edge[1]] = True
        self.assertAlmostEqual(metres.frontiers._facing(unknown, edge, self.origin), pi / 2)
        self.assertAlmostEqual(tau.frontiers._facing(unknown, edge, self.origin), pi / 2)

    def test_grid_unit_overrides_keep_legacy_distances_at_higher_speed(self):
        fixed = MapPipeline(
            self.grid, self.origin, view=self.pipeline.view,
            full_speed=0.0444 * 60, radius=0.18, turn_radius=0.6,
            frontier_match=0.4, facing_radius=0.5, seed_margin=0.2,
        )
        edge = self.grid.cell(0, 0)
        unknown = np.zeros(self.grid.shape, bool)
        unknown[edge[0], edge[1] + 10] = True
        unknown[edge[0] + 11, edge[1]] = True
        self.assertAlmostEqual(fixed.frontiers._facing(unknown, edge, self.origin), pi / 2)

        state, _ = self.update()
        old_edge = ("existing-frontier", 0, 0)
        _, frontier_id = fixed.frontiers._identity(state, [old_edge], 0.44, 0)
        self.assertNotEqual(frontier_id, old_edge[0])

        standable = np.zeros(self.grid.shape, bool)
        standable[edge[0] + 19, edge[1]] = True
        self.assertEqual(fixed._seed(standable, self.origin), edge)

    def test_frontier_counts_explicit_abandonments_once_and_retires_on_three(self):
        state, estimate = self.update()
        first = next(f for f in estimate.graph.frontiers if f.status == "open")
        mission = Mission(1, "explore", "frontier_explorer", first.frontier_id, None, 0.02, 0.15)
        state, _ = self.update(state, tick=2, mission=mission)
        mission = replace(mission, frame_index=2, target=None)
        state, estimate = self.update(state, tick=3, mission=mission)
        self.assertEqual({f.failed_attempts for f in estimate.graph.frontiers}, {0})
        for failures, frame in enumerate((3, 5, 7), start=1):
            mission = replace(mission, frame_index=frame, target="next-frontier", abandoned=first.frontier_id)
            state, _ = self.update(state, tick=frame + 1, mission=mission)
            state, estimate = self.update(state, tick=frame + 2, mission=mission)
            by_id = {f.frontier_id: f for f in estimate.graph.frontiers}
            self.assertEqual(by_id[first.frontier_id].failed_attempts, failures)
            self.assertNotIn("next-frontier", state.failed)
            # Three facing-level abandonments no longer retire a frontier that still has a
            # positive-gain unbanned view. Retirement waits for that view to be gone.
            frontier = by_id[first.frontier_id]
            if frontier.expected_gain > 0:
                self.assertEqual(frontier.status, "open")
            else:
                self.assertEqual(frontier.status, "unresolved")

    def test_recovery_escalation_counts_once_and_carries_its_blacklist(self):
        state, estimate = self.update()
        name = next(f.frontier_id for f in estimate.graph.frontiers if f.status == "open")
        outcome = RecoveryOutcome("episode-1", "escalated", "retrace", 4, name, 50)
        previous = state
        state, _ = self.update(previous, tick=2, recovery=outcome)
        _, estimate = self.update(state, tick=3, recovery=outcome)
        frontier = next(f for f in estimate.graph.frontiers if f.frontier_id == name)
        self.assertEqual((frontier.failed_attempts, frontier.blacklist_until), (1, 50))
        _, retry = self.update(previous, tick=2, recovery=outcome)
        self.assertEqual(retry.graph.frontiers, estimate.graph.frontiers)

    def test_gain_trace_stops_where_a_ray_crosses_a_diagonal_occluder(self):
        # An oblique wall rasterizes as diagonal neighbours. Half-cell samples can step from one side to the other
        # through the shared corner region without landing on a wall cell. The gain trace tests the segment
        # between samples; the floor it keeps is still the samples before the stop.
        grid = FloorGrid(4, 4, 0.025)
        view = GridView(1.2, 0.05, 1.5)
        occluders = np.zeros(grid.shape, bool)
        i0, j0 = grid.cell(0.5, -0.6)
        for k in range(-40, 60):
            occluders[i0 + k, j0 + k] = True  # a 45-degree wall, diagonal neighbours only, across the whole view
        xs, zs = grid.centres()
        beyond = (xs - 0.5) - (zs + 0.6) > 2 * grid.resolution  # cells more than two cells past the wall line
        for heading in (0.0, 0.3, -0.4, 1.0):
            with self.subTest(heading=heading):
                default = visible_floor_trace(grid, occluders, view, x=0, z=0, heading=heading)
                crossing = visible_floor_trace(grid, occluders, view, x=0, z=0, heading=heading, crossing=True)
                self.assertEqual(len(default), 3)
                self.assertEqual(len(crossing), 4)
                self.assertFalse(beyond.ravel()[crossing[0]].any())
                self.assertTrue(set(crossing[0].tolist()) <= set(default[0].tolist()))
                self.assertTrue(occluders.ravel()[crossing[2]].all())
                self.assertFalse(occluders.ravel()[crossing[3]].any())
        leaks = [beyond.ravel()[visible_floor_trace(grid, occluders, view, x=0, z=0, heading=h)[0]].any()
                 for h in (0.0, 0.3, -0.4, 1.0)]
        self.assertTrue(any(leaks))  # the default trace leaks through the corners

    def test_view_cache_drops_a_trace_when_an_occluder_lands_on_a_cell_it_crossed(self):
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import MapHistory, RayMap

        empty = np.zeros(self.grid.shape, bool)
        rays = RayMap(self.floor, self.wall, np.full(self.grid.shape, np.nan), empty,
                      {"place-0": self.origin}, {}, "place-0", "place-0")
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        history, _ = self.pipeline.update_rays(MapHistory(), self.origin, inputs, rays, graph_only=True)
        cache = history.view_cache[2]
        self.assertTrue(cache)
        self.assertTrue(all(len(entry) == 6 for entry in cache.values()))
        key, entry, cell = next(
            (key, entry, int(cell)) for key, entry in cache.items()
            for cell in np.setdiff1d(entry[3], np.union1d(entry[0], entry[1]))
        )
        occ = self.wall.copy()
        occ.ravel()[cell] = True
        history2, _ = self.pipeline.update_rays(history, self.origin, replace(inputs, frame_index=2),
                                                replace(rays, verified=occ), graph_only=True)
        kept = history2.view_cache[2].get(key)
        self.assertTrue(kept is None or kept is not entry)
        # Switching back to the unmasked input drops the traces that stopped at the removed cell.
        history3, _ = self.pipeline.update_rays(history2, self.origin, replace(inputs, frame_index=3), rays,
                                                graph_only=True)
        stopped = [k for k, value in history2.view_cache[2].items() if cell in value[2]]
        self.assertTrue(all(history3.view_cache[2].get(k) is not history2.view_cache[2][k] for k in stopped))

    def test_within_radius_dense_complement_erode_matches_dilate_and_view_cache_invalidates(self):
        import cv2
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import disk
        from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import MapHistory, RayMap

        rng = np.random.default_rng(7)
        for density in (0.05, 0.75):
            mask = rng.random((40, 40)) < density
            expected = cv2.dilate(mask.astype(np.uint8), disk(0.10 / 0.025)).astype(bool)
            np.testing.assert_array_equal(within_radius(mask, 0.10, 0.025), expected)

        empty = np.zeros(self.grid.shape, bool)
        rays = RayMap(self.floor, self.wall, np.full(self.grid.shape, np.nan), empty,
                      {"place-0": self.origin}, {}, "place-0", "place-0")
        inputs = UnderstandingInputs(1, 0, None, None, None, None, None)
        history, _ = self.pipeline.update_rays(MapHistory(), self.origin, inputs, rays, graph_only=True)
        self.assertIsNotNone(history.view_cache)
        self.assertTrue(history.view_cache[2])
        # Adding an occupied cell right in front of a cached ray key invalidates only affected entries.
        occ = self.wall.copy()
        occ[self.grid.cell(0.8, 0.0)] = True
        history2, _ = self.pipeline.update_rays(history, self.origin, replace(inputs, frame_index=2),
                                                replace(rays, verified=occ), graph_only=True)
        self.assertIsNotNone(history2.view_cache)
