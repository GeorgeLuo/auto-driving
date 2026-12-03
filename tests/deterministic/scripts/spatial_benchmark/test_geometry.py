from dataclasses import replace
from math import pi
import unittest

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid
from scripts.spatial_benchmark import geometry as g
from scripts.spatial_benchmark.truth import Box
from tests.deterministic.scripts.spatial_benchmark.fixtures import trajectory_with_box


class GeometryTests(unittest.TestCase):
    def test_rasterize_keeps_cells_touched_by_axis_aligned_box(self):
        trajectory = trajectory_with_box()
        box = Box(0, 0, 0.07, 0.07, 1, 0, True)
        grid = FloorGrid(1, 1, 0.1)
        mask = g.rasterize(replace(trajectory.scene, boxes=(box,)), grid, colliding_only=True)
        self.assertEqual(set(map(tuple, np.argwhere(mask))), {(4, 4), (4, 5), (5, 4), (5, 5)})

    def test_rotated_thin_box_covers_intersections_even_when_centres_miss(self):
        trajectory = trajectory_with_box()
        box = Box(0, 0, 0.45, 0.02, 1, pi / 4, True)
        grid = FloorGrid(1, 1, 0.1)
        mask = g.rasterize(replace(trajectory.scene, boxes=(box,)), grid, colliding_only=True)
        for point in ((0.12, -0.12), (0.10, -0.09), (-0.10, 0.09)):
            self.assertTrue(mask[grid.cell(*point)], point)
        self.assertFalse(mask[grid.cell(0.15, 0.15)])

    def test_blind_band_and_box_occlusion_do_not_count_as_observed_floor(self):
        trajectory = trajectory_with_box()
        scene, pose = trajectory.scene, trajectory.origin
        grid = g.floor_grid(scene)
        obstacles = g.rasterize(scene, grid, colliding_only=False)
        floor, walls = g.visible(scene, grid, obstacles, pose, 3)
        blind = grid.cell(0.10, 0)
        self.assertFalse(floor[blind])
        self.assertFalse(walls[blind])
        self.assertTrue(floor[grid.cell(0.8, 0)])
        self.assertTrue(walls[grid.cell(1.42, 0)])
        self.assertFalse(floor[grid.cell(2.0, 0)])
        self.assertTrue(floor[grid.cell(2.0, 0.8)])
        self.assertFalse(floor[grid.cell(-0.5, 0)])
