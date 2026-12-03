"""Render both providers' belief and the mission in place 0 for diagnosis."""

from __future__ import annotations

import math
from pathlib import Path

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import OriginFix, PlaceGraph
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import BeliefRaster, UNKNOWN
from scripts.spatial_benchmark.evaluation import DecisionSample
from scripts.spatial_benchmark.truth import Trajectory

CELL_PIXELS = 7


def render(path: Path, *, belief: BeliefRaster, trajectory: Trajectory, samples: list[DecisionSample],
           graph: PlaceGraph, origin_fix: OriginFix | None) -> None:
    """Show the estimated pose against the truth trail and the prior/verified map."""
    grid, observed = belief.grid, belief.observed
    colors = np.array([(54, 54, 54), (218, 224, 226), (20, 22, 24), (42, 115, 215)], dtype=np.uint8)
    visited = np.array([trajectory.relative(sample.pose)[:2] for sample in samples])
    i, j, _ = grid.cells(*visited.T)
    known = np.argwhere(observed != UNKNOWN)
    bounds = np.vstack((known, np.column_stack((i, j))))
    crop_start = np.maximum(0, bounds.min(axis=0) - 12)
    crop_end = np.minimum(grid.shape, bounds.max(axis=0) + 13)
    # Leave room for the legend on the first few decisions of a trial.
    missing_width = max(0, 95 - int(crop_end[0] - crop_start[0]))
    crop_start[0] = max(0, crop_start[0] - missing_width // 2)
    crop_end[0] = min(grid.shape[0], crop_end[0] + missing_width - missing_width // 2)
    floor = colors[observed[crop_start[0]:crop_end[0], crop_start[1]:crop_end[1]] + 1]
    nx, nz = floor.shape[:2]
    canvas = cv2.resize(floor.transpose(1, 0, 2), (nx * CELL_PIXELS, nz * CELL_PIXELS),
                        interpolation=cv2.INTER_NEAREST)

    def pixel(x: float, z: float) -> tuple[int, int]:
        return (round(((x + grid.columns / 2) / grid.resolution - crop_start[0]) * CELL_PIXELS),
                round(((z + grid.rows / 2) / grid.resolution - crop_start[1]) * CELL_PIXELS))

    times = np.linspace(0, 255, len(samples), dtype=np.uint8)
    trail = cv2.applyColorMap(times, cv2.COLORMAP_TURBO).reshape(-1, 3)
    for before, after, color in zip(samples[:-1], samples[1:], trail[1:], strict=True):
        cv2.line(canvas, pixel(*trajectory.relative(before.pose)[:2]), pixel(*trajectory.relative(after.pose)[:2]),
                 tuple(int(channel) for channel in color), 2, cv2.LINE_AA)
    for place in graph.places:
        cv2.circle(canvas, pixel(place.x, place.z), 5 if place.is_origin else 3, (70, 85, 225),
                   -1 if place.is_origin else 1, cv2.LINE_AA)
    sample = samples[-1]
    for frontier in graph.frontiers:
        start = pixel(frontier.x, frontier.z)
        end = pixel(frontier.x + 0.15 * math.cos(frontier.facing), frontier.z + 0.15 * math.sin(frontier.facing))
        chosen = frontier.frontier_id == sample.target
        color = (36, 221, 255) if chosen else (150, 154, 25) if frontier.status == "open" else (140, 130, 140)
        cv2.circle(canvas, start, 7 if chosen else 4, color, 2, cv2.LINE_AA)
        cv2.arrowedLine(canvas, start, end, color, 2, cv2.LINE_AA, tipLength=0.3)
        if chosen:
            cv2.putText(canvas, frontier.frontier_id, (start[0] + 8, start[1] - 6),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.45, color, 1, cv2.LINE_AA)
    def arrow(pose: tuple[float, float, float], color: tuple[int, int, int]) -> None:
        x, z, heading = pose
        cv2.arrowedLine(canvas, pixel(x, z), pixel(x + 0.22 * math.cos(heading), z + 0.22 * math.sin(heading)),
                        color, 2, cv2.LINE_AA, tipLength=0.4)

    arrow(trajectory.relative(samples[-2].pose), (255, 255, 255))
    if origin_fix is not None:
        arrow((origin_fix.x, origin_fix.z, origin_fix.heading), (245, 230, 70))
    canvas = cv2.copyMakeBorder(canvas, 34, 26, 0, 0, cv2.BORDER_CONSTANT, value=(24, 24, 24))
    cv2.putText(canvas, f"Decision {sample.decision}   {sample.phase}", (10, 23),
                cv2.FONT_HERSHEY_SIMPLEX, 0.65, (230, 230, 230), 1, cv2.LINE_AA)
    cv2.putText(canvas, "Gray unseen | light floor (incl. prior) | black verified wall | orange prior wall | cyan pose",
                (10, canvas.shape[0] - 9), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (230, 230, 230), 1, cv2.LINE_AA)
    if not cv2.imwrite(str(path), canvas):
        raise OSError(f"could not write {path}")
