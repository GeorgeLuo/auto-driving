"""Arcs the body can drive, checked against the clearance envelope and scored toward a goal.

Everything is in the body frame: x forward, y to the left, curvature and
headings counterclockwise, distances in action-seconds. A car-like body
cannot turn in place, so every motion is an arc of radius at least the
kinematics' turn radius, forward or in reverse.

Progress toward a goal is measured the way such a body has to drive: the
length of the shortest path of bounded curvature (Dubins), all forward or all
in reverse, from where an arc ends. A goal inside the turning circle is far
by that measure even when it is near in a straight line.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from statistics import NormalDist

from autonomy.decision_cycle.action.publication import read_control_applications
from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    Kinematics,
    OriginFix,
    SpatialContract,
)

STEP = 0.05  # action-seconds between rollout samples
MIN_TRAVEL = 0.1  # action-seconds an arc must stay clear to be driven at all
MARGIN = 0.02  # action-seconds kept between the footprint and a boundary, as the risk filter keeps
REVERSE_THROTTLE = 0.4

Pose = tuple[float, float, float]


@dataclass(frozen=True)
class Driving:
    """How a plugin drives toward a goal: speed, look-ahead, and the arcs it samples."""

    cruise: float = 0.6
    horizon: float = 1.5  # action-seconds rolled out per arc
    count: int = 21  # curvatures sampled across the steering range
    reverse_weight: float = 1.5  # cost of an action-second in reverse, relative to one forward
    cusp: float = 0.1  # action-seconds charged for changing between forward and reverse
    slow_within: float = 0.5  # action-seconds of path from the goal where throttle starts to fall
    min_throttle: float = 0.25


@dataclass(frozen=True)
class Arc:
    curvature: float  # per action-second, counterclockwise positive
    direction: int  # 1 forward, -1 reverse
    travel: float  # action-seconds driven before the first sample that leaves the envelope
    end: Pose  # body-frame pose at the end of that clear travel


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


def occluded(envelope: ClearanceEnvelope, point: tuple[float, float], z_score: float, *, slack: float) -> bool:
    """Whether a known obstacle stands between the body and ``point``, a body-frame point.

    Clearance that stops at unseen space is no obstacle: driving on reveals
    what is there. Only a bearing whose clearance ends at a seen or touched
    obstacle short of the point, less ``slack``, occludes it.
    """
    if not envelope.bearings:
        return False
    bearing, distance = math.atan2(point[1], point[0]), math.hypot(*point)
    gaps = sorted(range(len(envelope.bearings)),
                  key=lambda index: abs(math.remainder(envelope.bearings[index] - bearing, math.tau)))
    return any(envelope.provenance[index] != "abstain"
               and envelope.tau[index] - z_score * envelope.sigma[index] < distance - slack for index in gaps[:2])


def open_bearing(envelope: ClearanceEnvelope, target: tuple[float, float], z_score: float, *,
                 depth: float, inset: int = 2) -> tuple[float, float] | None:
    """The open bearing nearest ``target``'s, at least ``inset`` bins inside its open stretch.

    A bearing is open when its planned clearance reaches ``depth``. Following
    the open bearing nearest a hidden target skirts the obstacle hiding it, as
    along a wall toward a doorway, and keeping inside the stretch keeps the
    footprint off the obstacle's edge. Returns the bearing and its clearance, or
    None when no bearing is open far enough inside a stretch.
    """
    order = sorted(range(len(envelope.bearings)), key=lambda index: envelope.bearings[index])
    bearings = [envelope.bearings[index] for index in order]
    lower = [envelope.tau[index] - z_score * envelope.sigma[index] for index in order]
    count = len(lower)
    inside = [all(lower[(index + step) % count] >= depth for step in range(-inset, inset + 1))
              for index in range(count)]
    if not any(inside):
        return None
    aim = math.atan2(target[1], target[0])
    best = min((index for index in range(count) if inside[index]),
               key=lambda index: abs(math.remainder(bearings[index] - aim, math.tau)))
    return bearings[best], lower[best]


def pose_on_arc(curvature: float, travel: float) -> Pose:
    """Body-frame pose after a signed ``travel`` along an arc of ``curvature``."""
    if abs(curvature) < 1e-9:
        return travel, 0.0, 0.0
    heading = curvature * travel
    return math.sin(heading) / curvature, (1.0 - math.cos(heading)) / curvature, heading


def clear_travel(envelope: ClearanceEnvelope, curvature: float, direction: int, *, length: float,
                 z_score: float, margin: float = 0.0) -> tuple[float, Pose]:
    """How far along an arc, up to ``length``, the footprint stays ``margin`` inside the planned clearance.

    Returns that travel, a multiple of ``STEP``, and the body-frame pose there.
    Planning and the risk filter both use it, so a planned arc passes the filter.
    """
    travel, end = 0.0, (0.0, 0.0, 0.0)
    for sample in range(1, max(1, int(length / STEP)) + 1):
        pose = pose_on_arc(curvature, direction * sample * STEP)
        if math.hypot(pose[0], pose[1]) > lower_bound(envelope, math.atan2(pose[1], pose[0]), z_score) - margin:
            break
        travel, end = sample * STEP, pose
    return travel, end


def arcs(kinematics: Kinematics, envelope: ClearanceEnvelope, *, horizon: float, count: int,
         z_score: float, reverse: bool, margin: float = 0.0) -> list[Arc]:
    """Arcs across the steering range, each driven until it would leave the planned clearance.

    The envelope's lower bound makes a star-shaped region around the body in
    which the footprint is clear, so an arc stays clear while every sample on it
    does. An arc is rolled out for ``horizon`` or a quarter turn, whichever is
    shorter, so a tight arc never loops back on itself.
    """
    left, right = kinematics.yaw_rate_left, kinematics.yaw_rate_right
    curvatures = [-right + (left + right) * index / (count - 1) for index in range(count)]
    found = []
    for direction in (1, -1) if reverse else (1,):
        for curvature in curvatures:
            length = horizon if abs(curvature) < 1e-9 else min(horizon, math.pi / 2 / abs(curvature))
            travel, end = clear_travel(envelope, curvature, direction, length=length, z_score=z_score,
                                       margin=margin)
            found.append(Arc(curvature, direction, travel, end))
    return found


def dubins(start: Pose, goal: Pose, radius: float) -> tuple[str, tuple[float, float, float]]:
    """The shortest forward path of turn radius at least ``radius`` from ``start`` to ``goal``.

    Returns its word (L a left turn, S straight, R a right turn) and its three
    segment lengths in radii, from Shkel and Lumelsky's closed forms.
    """
    dx, dy = goal[0] - start[0], goal[1] - start[1]
    d = math.hypot(dx, dy) / radius
    theta = math.atan2(dy, dx) if d > 1e-12 else 0.0
    a, b = (start[2] - theta) % math.tau, (goal[2] - theta) % math.tau
    sa, sb, ca, cb, cab = math.sin(a), math.sin(b), math.cos(a), math.cos(b), math.cos(a - b)
    paths: list[tuple[str, tuple[float, float, float]]] = []
    square = 2 + d * d - 2 * cab + 2 * d * (sa - sb)
    if square >= 0:
        turn = math.atan2(cb - ca, d + sa - sb)
        paths.append(("LSL", ((turn - a) % math.tau, math.sqrt(square), (b - turn) % math.tau)))
    square = 2 + d * d - 2 * cab + 2 * d * (sb - sa)
    if square >= 0:
        turn = math.atan2(ca - cb, d - sa + sb)
        paths.append(("RSR", ((a - turn) % math.tau, math.sqrt(square), (turn - b) % math.tau)))
    square = -2 + d * d + 2 * cab + 2 * d * (sa + sb)
    if square >= 0:
        straight = math.sqrt(square)
        turn = math.atan2(-ca - cb, d + sa + sb) - math.atan2(-2.0, straight)
        paths.append(("LSR", ((turn - a) % math.tau, straight, (turn - b) % math.tau)))
    square = -2 + d * d + 2 * cab - 2 * d * (sa + sb)
    if square >= 0:
        straight = math.sqrt(square)
        turn = math.atan2(ca + cb, d - sa - sb) - math.atan2(2.0, straight)
        paths.append(("RSL", ((a - turn) % math.tau, straight, (b - turn) % math.tau)))
    cosine = (6 - d * d + 2 * cab + 2 * d * (sa - sb)) / 8
    if abs(cosine) <= 1:
        middle = (math.tau - math.acos(cosine)) % math.tau
        first = (a - math.atan2(ca - cb, d - sa + sb) + middle / 2) % math.tau
        paths.append(("RLR", (first, middle, (a - b - first + middle) % math.tau)))
    cosine = (6 - d * d + 2 * cab + 2 * d * (sb - sa)) / 8
    if abs(cosine) <= 1:
        middle = (math.tau - math.acos(cosine)) % math.tau
        first = (-a - math.atan2(ca - cb, d + sa - sb) + middle / 2) % math.tau
        paths.append(("LRL", (first, middle, (b - a - first + middle) % math.tau)))
    return min(paths, key=lambda path: sum(path[1]))


def path_to_pose(start: Pose, goal: Pose, radius: float) -> float:
    """Length of the shortest forward path from ``start`` to ``goal``, arriving at its heading."""
    return radius * sum(dubins(start, goal, radius)[1])


def path_to_point(start: Pose, point: tuple[float, float], radius: float) -> float:
    """Length of the shortest forward path from ``start`` to ``point``, arriving at any heading.

    It is a turn then a straight tangent. A point inside both turning circles
    takes about a full circle to reach.
    """
    dx, dy = point[0] - start[0], point[1] - start[1]
    cos, sin = math.cos(start[2]), math.sin(start[2])
    x, y = dx * cos + dy * sin, -dx * sin + dy * cos
    best = math.inf
    for side in (1.0, -1.0):
        distance = math.hypot(x, y - side * radius)
        if distance < radius:
            continue
        toward = math.atan2(y - side * radius, x)
        tangent = toward - side * math.acos(radius / distance)
        turn = (side * (tangent + side * math.pi / 2)) % math.tau
        best = min(best, radius * turn + math.sqrt(distance * distance - radius * radius))
    return best if math.isfinite(best) else math.tau * radius


def to_go(pose: Pose, point: tuple[float, float], heading: float | None, radius: float,
          reverse_weight: float) -> float:
    """Path length left from ``pose`` to ``point``: all forward, or all in reverse at ``reverse_weight``.

    With ``heading`` the path must arrive facing it.
    """
    backward = (pose[0], pose[1], pose[2] + math.pi)
    if heading is None:
        return min(path_to_point(pose, point, radius), reverse_weight * path_to_point(backward, point, radius))
    return min(path_to_pose(pose, (*point, heading), radius),
               reverse_weight * path_to_pose(backward, (*point, heading + math.pi), radius))


def best_arc(candidates: list[Arc], point: tuple[float, float], heading: float | None, *, radius: float,
             min_travel: float, reverse_weight: float, moving: int = 0, cusp: float = 0.0) -> Arc | None:
    """The clear arc with the shortest path to the goal through some point of it.

    Each arc is scored at its best point at least ``min_travel`` along it: the
    travel to there plus the path left from there. Only the first moments of
    the arc are driven before the next decision, so an arc that would overshoot
    a turn later is not penalized for it. Changing direction from ``moving``
    costs ``cusp``, so a manoeuvre is carried through rather than dithered.
    """
    usable = [arc for arc in candidates if arc.travel >= min_travel]
    if not usable:
        return None

    def cost(arc: Arc) -> float:
        weight = reverse_weight if arc.direction < 0 else 1.0
        best = math.inf
        for sample in range(max(1, round(min_travel / STEP)), round(arc.travel / STEP) + 1):
            pose = pose_on_arc(arc.curvature, arc.direction * sample * STEP)
            best = min(best, weight * sample * STEP + to_go(pose, point, heading, radius, reverse_weight))
        switch = cusp if moving and arc.direction != moving else 0.0
        return best + switch + 1e-3 * abs(arc.curvature)

    return min(usable, key=cost)


def moving_direction(shared_memory: SharedMemory | None) -> int:
    """The direction of the latest applied command: 1 forward, -1 reverse, 0 stopped or unknown."""
    applications = read_control_applications(shared_memory)
    if not applications or applications[-1].control is None:
        return 0
    throttle = applications[-1].control.throttle
    return 1 if throttle > 0 else -1 if throttle < 0 else 0


def drive_toward(contract: SpatialContract, goal: tuple[float, float], driving: Driving, *, eps: float,
                 heading: float | None = None, moving: int = 0) -> ProposedVehicleCommand | None:
    """A command along the best clear arc toward ``goal`` in the frame of place 0, or None.

    With ``heading`` the body should arrive facing it; without, any arrival
    heading will do. ``moving`` is the direction of the command in force.
    """
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return None
    point = body_point(fix, *goal)
    facing = None if heading is None else math.remainder(heading - fix.heading, math.tau)
    radius = kinematics.turn_radius
    sampled = arcs(kinematics, contract.envelope, horizon=driving.horizon, count=driving.count,
                   z_score=NormalDist().inv_cdf(1.0 - eps), reverse=True, margin=MARGIN)
    arc = best_arc(sampled, point, facing, radius=radius, min_travel=MIN_TRAVEL,
                   reverse_weight=driving.reverse_weight, moving=moving, cusp=driving.cusp)
    if arc is None:
        return None
    remaining = to_go((0.0, 0.0, 0.0), point, facing, radius, driving.reverse_weight)
    throttle = (max(driving.min_throttle, min(driving.cruise, driving.cruise * remaining / driving.slow_within))
                if arc.direction > 0 else REVERSE_THROTTLE)
    return command(arc, kinematics, throttle)


def command(arc: Arc, kinematics: Kinematics, throttle: float) -> ProposedVehicleCommand:
    """Steering and throttle that drive ``arc``; steering -1 is full left."""
    full_lock = kinematics.yaw_rate_left if arc.curvature >= 0 else kinematics.yaw_rate_right
    steering = -arc.curvature / full_lock + kinematics.trim
    return ProposedVehicleCommand(
        steering=max(-1.0, min(1.0, steering)), throttle=arc.direction * abs(throttle),
    )
