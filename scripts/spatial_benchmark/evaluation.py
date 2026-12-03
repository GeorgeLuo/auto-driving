"""Grade physical trial outcomes from simulator truth and check mission completion signals.

``spec_grade`` applies the navigation spec's mission terms with the
thresholds registered before the first run (``CRITERIA``). ``legacy_grade``
repeats eval_suite_v1's room grading, so results compare with earlier
builds; its impacts are simulator contacts rather than the old stall
heuristic.
"""

from __future__ import annotations

import json
import math
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import wavefront, within_radius
from scripts.spatial_benchmark import geometry as g
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Trajectory, contact_bearing_and_severity, relative_pose

ENTRY_DEPTH_M = 0.4
RETURN_RADIUS_M = 0.75
LEGACY_STOP_DECISIONS = 10
IMPACT_LIMIT = 3
TOLERANCE = 1e-9


@dataclass(frozen=True)
class Criteria:
    coverage: float = 0.95  # share of the reachable floor the camera observed
    position: float = 0.34  # action-seconds from the start: 0.75 m at nominal speed
    heading: float = 0.5  # radians from the start heading
    stop_decisions: int = 10  # trailing decisions with zero throttle and no motion
    contacts: int = 0


CRITERIA = Criteria()
SLACK = Criteria(coverage=0.90, position=0.68, heading=1.0)
SLACK_LIMIT_MULTIPLIER = 2


@dataclass(frozen=True)
class DecisionSample:
    decision: int
    frame: int
    pose: SimPose
    throttle: float
    steering: float
    phase: str | None
    target: str | None
    verdict: str | None
    contact: bool


@dataclass(frozen=True)
class Room:
    bounds: tuple[float, float, float, float]


@dataclass(frozen=True)
class Doorway:
    areas: tuple[str, str]
    segment: tuple[tuple[float, float], tuple[float, float]]

    @property
    def axis(self) -> int:
        """The axis the doorway's plane is normal to: 1 when the segment runs along x."""
        return int(self.segment[0][1] == self.segment[1][1])

    def crossed(self, before: tuple[float, float], after: tuple[float, float]) -> bool:
        axis, lateral = self.axis, 1 - self.axis
        plane = self.segment[0][axis]
        delta = after[axis] - before[axis]
        if delta == 0:
            return False
        fraction = (plane - before[axis]) / delta
        crossing = before[lateral] + fraction * (after[lateral] - before[lateral])
        low, high = sorted(point[lateral] for point in self.segment)
        return 0 <= fraction <= 1 and low <= crossing <= high

    def depth(self, position: tuple[float, float], bounds: tuple[float, float, float, float]) -> float:
        axis = self.axis
        plane = self.segment[0][axis]
        centre = (bounds[axis] + bounds[axis + 2]) / 2
        return math.copysign(1.0, centre - plane) * (position[axis] - plane)


@dataclass(frozen=True)
class Layout:
    start_area: str
    areas: dict[str, tuple[float, float, float, float]]
    doorways: tuple[Doorway, ...]

    @classmethod
    def load(cls, path: Path) -> Layout:
        record = json.loads(path.read_text(encoding="utf-8"))
        return cls(
            record["start_area"], {name: tuple(bounds) for name, bounds in record["areas"].items()},
            tuple(Doorway(tuple(door["areas"]), tuple(tuple(point) for point in door["segment"]))
                  for door in record["doorways"].values()),
        )

    def area_at(self, position: tuple[float, float]) -> str | None:
        return next((name for name, (x0, z0, x1, z1) in self.areas.items()
                     if x0 <= position[0] <= x1 and z0 <= position[1] <= z1), None)


def spec_grade(trajectory: Trajectory, samples: list[DecisionSample], *, open_frontiers: int, budget: int,
               criteria: Criteria = CRITERIA) -> dict[str, Any]:
    """Count a stop from native frames and applied commands, independent of the mission phase."""
    scene = trajectory.scene
    coverage = observed_reachable(trajectory, samples)
    contacts = contact_events(trajectory)
    final = samples[-1].pose
    x, z, heading = relative_pose(trajectory.origin, final, scene.full_speed)
    stuck = any(sample.phase == "stuck_reported" for sample in samples)
    stopped = 0
    for previous, sample in zip(reversed(samples[:-1]), reversed(samples[1:]), strict=True):
        if not stationary_decision(trajectory, previous.frame, sample):
            break
        stopped += 1
    checks = {
        "coverage": coverage >= criteria.coverage,
        "frontiers_left": open_frontiers == 0,
        "contacts": len(contacts) <= criteria.contacts,
        "returned": math.hypot(x, z) <= criteria.position,
        "heading": abs(heading) <= criteria.heading,
        "stopped": stopped >= criteria.stop_decisions,
        "not_stuck": not stuck,
        "budget": samples[-1].decision <= budget,
    }
    return {
        "passed": all(checks.values()), "failed_checks": [name for name, ok in checks.items() if not ok],
        "coverage": round(coverage, 4), "open_frontiers": open_frontiers, "contacts": len(contacts),
        "max_severity": max((event["severity"] for event in contacts), default=0.0),
        "contact_events": contacts,
        "return_distance_tau": round(math.hypot(x, z), 4),
        "return_distance_m": round(math.hypot(x, z) * scene.full_speed, 4),
        "return_heading_rad": round(abs(heading), 4), "stopped_decisions": stopped, "stuck_reported": stuck,
        "decisions": samples[-1].decision, "travelled_tau": round(travelled(trajectory), 3),
        "criteria": asdict(criteria),
    }


def stationary_decision(trajectory: Trajectory, previous_frame: int, sample: DecisionSample) -> bool:
    """Even motion that cancels out before the decision ends breaks a stop."""
    if sample.throttle != 0.0:
        return False
    before = trajectory.frames[previous_frame].pose
    return all((frame.pose.x, frame.pose.z, frame.pose.heading) == (before.x, before.z, before.heading)
               for frame in trajectory.frames[previous_frame + 1:sample.frame + 1])


def legacy_grade(layout: Layout, samples: list[DecisionSample], trajectory: Trajectory, *,
                 budget: int) -> dict[str, Any]:
    depths = dict.fromkeys(set(layout.areas) - {layout.start_area}, 0.0)
    turns = dict(depths)
    sequence = [layout.area_at((samples[0].pose.x, samples[0].pose.z))]
    entering: Doorway | None = None
    visit_yaw = 0.0
    for before, after in zip(samples, samples[1:], strict=False):
        previous_position, position = (before.pose.x, before.pose.z), (after.pose.x, after.pose.z)
        previous_area, area = sequence[-1], layout.area_at(position)
        if area != previous_area:
            sequence.append(area)
            entering, visit_yaw = None, 0.0
            entering = next((door for door in layout.doorways if {previous_area, area} == set(door.areas)
                             and door.crossed(previous_position, position)), None)
        if area is None or area not in depths or entering is None:
            continue
        depths[area] = max(depths[area], entering.depth(position, layout.areas[area]))
        if previous_area == area:
            visit_yaw += math.remainder(after.pose.heading - before.pose.heading, math.tau)
            turns[area] = max(turns[area], abs(visit_yaw))
    distance = math.hypot(samples[-1].pose.x - samples[0].pose.x, samples[-1].pose.z - samples[0].pose.z)
    checks = {
        "rooms_entered": all(depth >= ENTRY_DEPTH_M - TOLERANCE for depth in depths.values()),
        "rooms_surveyed": all(turn >= math.tau - TOLERANCE for turn in turns.values()),
        "returned": sequence[-1] == layout.start_area and distance <= RETURN_RADIUS_M,
        "stopped": legacy_stop(samples) >= LEGACY_STOP_DECISIONS,
        "impacts": len(contact_events(trajectory)) <= IMPACT_LIMIT,
        "budget": samples[-1].decision <= budget,
    }
    return {
        "exploration_success": checks["rooms_entered"] and checks["rooms_surveyed"],
        "full_success": all(checks.values()), "failed_checks": [name for name, ok in checks.items() if not ok],
        "rooms": {name: {"depth_m": round(depths[name], 3), "net_rotation_rad": round(turns[name], 3)}
                  for name in depths},
        "return_distance_m": round(distance, 4), "area_sequence": sequence,
    }


def observed_reachable(trajectory: Trajectory, samples: list[DecisionSample]) -> float:
    scene = trajectory.scene
    grid = g.floor_grid(scene)
    occluders = g.rasterize(scene, grid, colliding_only=False)
    colliders = g.rasterize(scene, grid, colliding_only=True)
    free = ~within_radius(colliders, scene.radius) & g.inside_edges(grid, scene.radius)
    reachable = np.isfinite(wavefront(free, grid.cell(trajectory.origin.x, trajectory.origin.z)))
    seen = np.zeros(grid.shape, bool)
    for sample in samples:
        floor, _ = g.visible(scene, grid, occluders, sample.pose, g.VIEW_RANGE * scene.full_speed)
        seen |= floor
    return float((seen & reachable).sum() / max(reachable.sum(), 1))


def contact_events(trajectory: Trajectory) -> list[dict[str, Any]]:
    """One event per run of contact frames, with its frame, bearing and severity."""
    events = []
    frames = trajectory.frames
    for index in range(1, len(frames)):
        if frames[index].contact and not frames[index - 1].contact:
            bearing, severity = contact_bearing_and_severity(trajectory.scene, frames[index])
            events.append({"frame": frames[index].pose.frame, "bearing": round(bearing, 3),
                           "severity": round(severity, 3)})
    return events


def legacy_stop(samples: list[DecisionSample]) -> int:
    count = 0
    for sample in reversed(samples):
        if sample.decision == 0 or sample.throttle != 0:
            break
        count += 1
    return count


def travelled(trajectory: Trajectory) -> float:
    frames = trajectory.frames
    return sum(math.hypot(b.pose.x - a.pose.x, b.pose.z - a.pose.z) for a, b in zip(frames, frames[1:], strict=False)
               ) / trajectory.scene.full_speed


@dataclass(frozen=True)
class GradeWindow:
    """Retain the exact stop point and frontier count for a grade on the shared trace."""

    termination: str
    budget: int
    open_frontiers: int
    decision: int

    def grade(self, trajectory: Trajectory, samples: list[DecisionSample], criteria: Criteria) -> dict[str, Any]:
        prefix = samples[:self.decision + 1]
        frames = trajectory.frames[:prefix[-1].frame + 1]
        return spec_grade(Trajectory(trajectory.scene, trajectory.origin, frames), prefix,
                          open_frontiers=self.open_frontiers, budget=self.budget, criteria=criteria)


def trial_termination(*, decision: int, stop: str | None, budget: int, stall_no_new_room: int | None,
                      missing_rooms: bool, last_new_room: int) -> str | None:
    """Apply both run limits in the same order as the original benchmark loop."""
    if stop is not None:
        return stop
    if missing_rooms and stall_no_new_room is not None and decision - last_new_room >= stall_no_new_room:
        return "stalled"
    return "budget" if decision >= budget else None


def drift_metrics(truth: list[tuple[float, float, float]], estimated: list[tuple[float, float, float]],
                  exposure_tau: list[float]) -> dict[str, float | int | None]:
    """Align one rigid SE(2) transform and measure relative translation over one action-second of travel."""
    count = len(truth)
    if count == 0:
        return {"samples": 0, "ate_final_tau": None, "ate_rms_tau": None, "rpe_per_action_second": None}
    actual, guess = np.asarray(truth), np.asarray(estimated)
    a = actual[:, :2] - actual[:, :2].mean(axis=0)
    b = guess[:, :2] - guess[:, :2].mean(axis=0)
    # The closed-form proper 2D rotation keeps scale fixed.
    yaw = math.atan2(float(b[:, 0] @ a[:, 1] - b[:, 1] @ a[:, 0]), float(np.sum(a * b)))
    cos, sin = math.cos(yaw), math.sin(yaw)
    errors = np.linalg.norm(b @ np.array(((cos, sin), (-sin, cos))) - a, axis=1)
    progress = np.asarray(exposure_tau)
    interval = min(1.0, float(progress[-1] - progress[0]))
    rpe = None
    if interval > 1e-9:
        _, unique = np.unique(progress, return_index=True)
        start = unique[(progress[unique] + interval) <= progress[-1] + 1e-12]
        end = progress[start] + interval
        relative = (_relative_translations(guess, progress, start, end)
                    - _relative_translations(actual, progress, start, end))
        rpe = float(np.sqrt(np.mean(np.sum(relative ** 2, axis=1)))) / interval
    return {
        "samples": count,
        "ate_final_tau": float(errors[-1]),
        "ate_rms_tau": float(np.sqrt(np.mean(errors ** 2))),
        "rpe_per_action_second": rpe,
    }


def _relative_translations(poses: np.ndarray, progress: np.ndarray, start: np.ndarray, end: np.ndarray) -> np.ndarray:
    right = np.searchsorted(progress, end, side="left").clip(1, len(progress) - 1)
    left = right - 1
    fraction = ((end - progress[left]) / np.maximum(progress[right] - progress[left], 1e-12)).clip(0, 1)
    dx, dz = (poses[left, :2] + fraction[:, None] * (poses[right, :2] - poses[left, :2]) - poses[start, :2]).T
    cos, sin = np.cos(poses[start, 2]), np.sin(poses[start, 2])
    return np.column_stack((dx * cos + dz * sin, -dx * sin + dz * cos))
