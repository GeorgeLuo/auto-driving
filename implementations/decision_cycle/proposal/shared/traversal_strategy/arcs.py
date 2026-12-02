"""Arcs the body can drive, checked against the clearance envelope and scored toward a target.

Everything is in the body frame: x forward, y to the left, curvature and
headings counterclockwise, distances in action-seconds. A car-like body
cannot turn in place, so every motion is an arc of radius at least the
kinematics' turn radius, forward or in reverse.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from statistics import NormalDist

from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    Kinematics,
    OriginFix,
    SpatialContract,
)

STEP = 0.05  # action-seconds between rollout samples
MIN_TRAVEL = 0.1  # action-seconds an arc must stay clear to be driven at all
REVERSE_THROTTLE = 0.4


@dataclass(frozen=True)
class Driving:
    """How a plugin drives toward a goal: speed, look-ahead, and the arcs it samples."""

    cruise: float = 0.6
    horizon: float = 1.5  # action-seconds rolled out per arc
    count: int = 21  # curvatures sampled across the steering range
    reverse_penalty: float = 0.4  # action-seconds charged for backing up instead of driving forward
    slow_within: float = 0.5  # action-seconds from the goal where throttle starts to fall
    min_throttle: float = 0.25


@dataclass(frozen=True)
class Arc:
    curvature: float  # per action-second, counterclockwise positive
    direction: int  # 1 forward, -1 reverse
    travel: float  # action-seconds driven before the first sample that leaves the envelope
    end: tuple[float, float, float]  # body-frame pose at the end of that clear travel


def body_point(fix: OriginFix, x: float, z: float) -> tuple[float, float]:
    """A point of the frame of place 0, in the body frame."""
    dx, dz = x - fix.x, z - fix.z
    cos, sin = math.cos(fix.heading), math.sin(fix.heading)
    return dx * cos + dz * sin, -dx * sin + dz * cos


def lower_bound(envelope: ClearanceEnvelope, bearing: float, z_score: float) -> float:
    """Clearance to plan on along ``bearing``: the smaller lower bound of its two nearest bins."""
    if not envelope.bearings:
        return 0.0
    gaps = sorted(range(len(envelope.bearings)),
                  key=lambda index: abs(math.remainder(envelope.bearings[index] - bearing, math.tau)))
    return min(envelope.tau[index] - z_score * envelope.sigma[index] for index in gaps[:2])


def pose_on_arc(curvature: float, travel: float) -> tuple[float, float, float]:
    """Body-frame pose after a signed ``travel`` along an arc of ``curvature``."""
    if abs(curvature) < 1e-9:
        return travel, 0.0, 0.0
    heading = curvature * travel
    return math.sin(heading) / curvature, (1.0 - math.cos(heading)) / curvature, heading


def arcs(kinematics: Kinematics, envelope: ClearanceEnvelope, *, horizon: float, count: int,
         z_score: float, reverse: bool) -> list[Arc]:
    """Arcs across the steering range, each driven until it would leave the planned clearance."""
    left, right = kinematics.yaw_rate_left, kinematics.yaw_rate_right
    curvatures = [-right + (left + right) * index / (count - 1) for index in range(count)]
    found = []
    for direction in (1, -1) if reverse else (1,):
        for curvature in curvatures:
            travel, end = 0.0, (0.0, 0.0, 0.0)
            for sample in range(1, int(horizon / STEP) + 1):
                pose = pose_on_arc(curvature, direction * sample * STEP)
                if math.hypot(pose[0], pose[1]) > lower_bound(envelope, math.atan2(pose[1], pose[0]), z_score):
                    break
                travel, end = sample * STEP, pose
            found.append(Arc(curvature, direction, travel, end))
    return found


def toward(candidates: list[Arc], target: tuple[float, float], *, min_travel: float,
           reverse_penalty: float) -> Arc | None:
    """The arc whose clear travel ends nearest the target and facing it."""
    usable = [arc for arc in candidates if arc.travel >= min_travel]
    if not usable:
        return None

    def cost(arc: Arc) -> float:
        x, y, heading = arc.end
        remaining = math.hypot(target[0] - x, target[1] - y)
        facing = abs(math.remainder(math.atan2(target[1] - y, target[0] - x) - heading, math.tau))
        return remaining + 0.3 * facing + (reverse_penalty if arc.direction < 0 else 0.0) + 0.02 * abs(arc.curvature)

    return min(usable, key=cost)


def drive_toward(contract: SpatialContract, goal: tuple[float, float], driving: Driving,
                 *, eps: float) -> ProposedVehicleCommand | None:
    """A command along the best clear arc toward ``goal`` in the frame of place 0, or None."""
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return None
    target = body_point(fix, *goal)
    sampled = arcs(kinematics, contract.envelope, horizon=driving.horizon, count=driving.count,
                   z_score=NormalDist().inv_cdf(1.0 - eps), reverse=True)
    arc = toward(sampled, target, min_travel=MIN_TRAVEL, reverse_penalty=driving.reverse_penalty)
    if arc is None:
        return None
    distance = math.hypot(*target)
    throttle = (max(driving.min_throttle, min(driving.cruise, driving.cruise * distance / driving.slow_within))
                if arc.direction > 0 else REVERSE_THROTTLE)
    return command(arc, kinematics, throttle)


def command(arc: Arc, kinematics: Kinematics, throttle: float) -> ProposedVehicleCommand:
    """Steering and throttle that drive ``arc``; steering -1 is full left."""
    full_lock = kinematics.yaw_rate_left if arc.curvature >= 0 else kinematics.yaw_rate_right
    steering = -arc.curvature / full_lock + kinematics.trim
    return ProposedVehicleCommand(
        steering=max(-1.0, min(1.0, steering)), throttle=arc.direction * abs(throttle),
    )
