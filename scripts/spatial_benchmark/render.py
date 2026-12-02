"""Render the oracle's map and the mission on the same world grid for diagnosis."""

from __future__ import annotations

import math
from pathlib import Path

import cv2
import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import PlaceGraph
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FloorGrid, UNKNOWN
from scripts.spatial_benchmark.evaluation import DecisionSample
from scripts.spatial_benchmark.truth import Trajectory, world_point

CELL_PIXELS = 7


def render(path: Path, *, grid: FloorGrid, observed: np.ndarray, obstacles: np.ndarray,
           trajectory: Trajectory, samples: list[DecisionSample], graph: PlaceGraph) -> None:
    """Show unseen obstacles in the debug image without giving them to the strategy."""
    colors = np.array([(54, 54, 54), (218, 224, 226), (30, 32, 34)], dtype=np.uint8)
    floor = colors[observed + 1]
    floor[(observed == UNKNOWN) & obstacles] = (82, 62, 137)
    nx, nz = grid.shape
    canvas = cv2.resize(floor.transpose(1, 0, 2), (nx * CELL_PIXELS, nz * CELL_PIXELS),
                        interpolation=cv2.INTER_NEAREST)

    def pixel(x: float, z: float) -> tuple[int, int]:
        return (round((x + grid.columns / 2) / grid.resolution * CELL_PIXELS),
                round((z + grid.rows / 2) / grid.resolution * CELL_PIXELS))

    def anchor(x: float, z: float) -> tuple[int, int]:
        return pixel(*world_point(trajectory.origin, x, z, trajectory.scene.full_speed))

    times = np.linspace(0, 255, len(samples), dtype=np.uint8)
    trail = cv2.applyColorMap(times, cv2.COLORMAP_TURBO).reshape(-1, 3)
    for before, after, color in zip(samples[:-1], samples[1:], trail[1:], strict=True):
        cv2.line(canvas, pixel(before.pose.x, before.pose.z), pixel(after.pose.x, after.pose.z),
                 tuple(int(channel) for channel in color), 2, cv2.LINE_AA)
    for place in graph.places:
        cv2.circle(canvas, anchor(place.x, place.z), 5 if place.is_origin else 3, (70, 85, 225),
                   -1 if place.is_origin else 1, cv2.LINE_AA)
    sample = samples[-1]
    for frontier in graph.frontiers:
        start = anchor(frontier.x, frontier.z)
        end = anchor(frontier.x + 0.15 * math.cos(frontier.facing), frontier.z + 0.15 * math.sin(frontier.facing))
        chosen = frontier.frontier_id == sample.target
        color = (36, 221, 255) if chosen else (150, 154, 25) if frontier.status == "open" else (140, 130, 140)
        cv2.circle(canvas, start, 7 if chosen else 4, color, 2, cv2.LINE_AA)
        cv2.arrowedLine(canvas, start, end, color, 2, cv2.LINE_AA, tipLength=0.3)
        if chosen:
            cv2.putText(canvas, frontier.frontier_id, (start[0] + 8, start[1] - 6),
                        cv2.FONT_HERSHEY_SIMPLEX, 0.45, color, 1, cv2.LINE_AA)
    pose = sample.pose
    cv2.arrowedLine(canvas, pixel(pose.x, pose.z),
                    pixel(pose.x + 0.22 * math.cos(pose.heading), pose.z + 0.22 * math.sin(pose.heading)),
                    (255, 255, 255), 2, cv2.LINE_AA, tipLength=0.4)
    canvas = cv2.copyMakeBorder(canvas, 34, 26, 0, 0, cv2.BORDER_CONSTANT, value=(24, 24, 24))
    cv2.putText(canvas, f"Decision {sample.decision}   {sample.phase}", (10, 23),
                cv2.FONT_HERSHEY_SIMPLEX, 0.65, (230, 230, 230), 1, cv2.LINE_AA)
    cv2.putText(canvas, "Gray unseen | light free | black occupied | purple unseen obstacle",
                (10, canvas.shape[0] - 9), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (230, 230, 230), 1, cv2.LINE_AA)
    if not cv2.imwrite(str(path), canvas):
        raise OSError(f"could not write {path}")
