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
from bisect import bisect_left
from collections.abc import Iterator
from dataclasses import dataclass
from statistics import NormalDist

import numpy as np

from autonomy.decision_cycle.action.publication import read_control_applications
from autonomy.decision_cycle.proposal.values import ProposedVehicleCommand
from autonomy.shared_memory import SharedMemory
from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    EpistemicNeed,
    Kinematics,
    OriginFix,
    SpatialContract,
)

STEP = 0.05  # action-seconds between rollout samples
MIN_TRAVEL = 0.05  # action-seconds an arc must stay clear to be driven at all
MARGIN = 0.02  # action-seconds kept between the footprint and a boundary, as the risk filter keeps
ZERO_PARALLAX_MARGIN = 0.06  # action-seconds reserved for braking on unverified floor
ZERO_PARALLAX_CAP = 0.5
REVERSE_THROTTLE = 0.65

Pose = tuple[float, float, float]


@dataclass(frozen=True)
class Driving:
    """How a plugin drives toward a goal: speed, look-ahead, and the arcs it samples."""

    cruise: float = 0.85
    horizon: float = 1.5  # action-seconds rolled out per arc
    count: int = 21  # curvatures sampled across the steering range
    reverse_weight: float = 1.5  # cost of an action-second in reverse, relative to one forward
    cusp: float = 0.18  # action-seconds charged for changing between forward and reverse
    slow_within: float = 0.5  # action-seconds of path from the goal where throttle starts to fall
    min_throttle: float = 0.25
    reverse_cruise: float = REVERSE_THROTTLE
    position_tolerance: float = 0.1  # action-seconds
    heading_tolerance: float = 0.35  # radians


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


def dock_body_goal(measurement: OriginFix, envelope_heading: float | None) -> tuple[float, float]:
    """Place-0 origin in the envelope body frame.

    The displacement comes from the dock measurement. The rotation is the
    heading the clearance envelope was built in (``state.pose``). With no
    envelope heading this is ``body_point(measurement, 0, 0)``.
    """
    heading = measurement.heading if envelope_heading is None else envelope_heading
    dx, dz = -measurement.x, -measurement.z
    cos, sin = math.cos(heading), math.sin(heading)
    return dx * cos + dz * sin, -dx * sin + dz * cos


def commit_dwell_ticks(dock_cruise: float, dt: float) -> int:
    """Ticks a dock leg is held before a cost comparison may release it.

    ``2 * STEP`` is two rollout samples. At ``dock_cruise`` that distance takes
    ``2 * STEP / (dock_cruise * dt)`` decisions. The hold is at least two ticks,
    so a one-tick reversal cannot satisfy the tick clause. ``dt <= 0`` has not
    been measured; the hold stays at that minimum rather than inventing an interval.
    """
    if dock_cruise <= 0.0 or dt <= 0.0:
        return 2
    return max(2, math.ceil(2 * STEP / (dock_cruise * dt) - 1e-12))


def dock_throttle(cruise: float, slow_within: float, remaining: float, reaction: float) -> float:
    """Dock speed: ``min(cruise, max(0, cruise * remaining / slow_within), remaining / reaction)``.

    ``remaining`` is a ``to_go`` length. ``to_go`` has no position or heading
    tolerance, so this is 0 only at ``(x, z, h) = (0, 0, 0)`` and strictly
    positive for any other goal pose when cruise and reaction are positive.
    ``phase == "stop"`` commands 0 before this is called. A zero ``slow_within``
    or ``reaction`` drops that factor rather than dividing by zero.
    """
    ramp = cruise if slow_within <= 0.0 else cruise * remaining / slow_within
    law = remaining / reaction if reaction > 0.0 else math.inf
    return min(cruise, max(0.0, ramp), law)


def lower_bound(envelope: ClearanceEnvelope, bearing: float, z_score: float) -> float:
    """Clearance to plan on along a bearing, using the smaller of the nearest bounds."""
    return min((envelope.tau[index] - z_score * envelope.sigma[index]
                for index in _nearest_bearings(envelope, bearing)), default=0.0)


def _nearest_bearings(envelope: ClearanceEnvelope, bearing: float) -> list[int]:
    return sorted(range(len(envelope.bearings)),
                  key=lambda index: abs(math.remainder(envelope.bearings[index] - bearing, math.tau)))[:2]


@dataclass(frozen=True)
class PolarClearance:
    """Prepared bounds for checking many points in the same body frame."""

    bearings: tuple[float, ...]
    bounds: tuple[float, ...]

    @classmethod
    def from_envelope(cls, envelope: ClearanceEnvelope, z_score: float, margin: float) -> PolarClearance:
        pairs = sorted((bearing % math.tau, tau - z_score * sigma - margin)
                       for bearing, tau, sigma in zip(envelope.bearings, envelope.tau, envelope.sigma, strict=True))
        return cls(tuple(bearing for bearing, _ in pairs), tuple(bound for _, bound in pairs))

    def allows(self, x: float, y: float) -> bool:
        if not self.bearings:
            return False
        before, after = _bracket(self.bearings, math.atan2(y, x))
        return math.hypot(x, y) <= min(self.bounds[before], self.bounds[after])


def _bracket(bearings: tuple[float, ...], angle: float) -> tuple[int, int]:
    index = bisect_left(bearings, angle % math.tau)
    return index - 1, index % len(bearings)


def occluded(envelope: ClearanceEnvelope, point: tuple[float, float], z_score: float, *, slack: float) -> bool:
    """Whether a known obstacle stands between the body and ``point``, a body-frame point.

    Clearance that stops at unseen space is no obstacle: driving on reveals
    what is there. Only a bearing whose clearance ends at a seen or touched
    obstacle short of the point, less ``slack``, occludes it.
    """
    bearing, distance = math.atan2(point[1], point[0]), math.hypot(*point)
    return any(envelope.provenance[index] != "abstain"
               and envelope.tau[index] - z_score * envelope.sigma[index] < distance - slack
               for index in _nearest_bearings(envelope, bearing))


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
    clearance = PolarClearance.from_envelope(envelope, z_score, margin)
    return _clear_travel(clearance, curvature, direction, length)


def _clear_travel(clearance: PolarClearance, curvature: float, direction: int, length: float) -> tuple[float, Pose]:
    travel, end = 0.0, (0.0, 0.0, 0.0)
    for sample in range(1, int((length + 1e-9) / STEP) + 1):
        pose = pose_on_arc(curvature, direction * sample * STEP)
        if not clearance.allows(pose[0], pose[1]):
            break
        travel, end = sample * STEP, pose
    return travel, end


def crosses_zero_parallax(envelope: ClearanceEnvelope, curvature: float, direction: int, travel: float) -> bool:
    """Check the same polar bins used to clear samples along a commanded arc."""
    if travel <= 0 or not any(envelope.zero_parallax):
        return False
    pairs = sorted((bearing % math.tau, flag) for bearing, flag in zip(
        envelope.bearings, envelope.zero_parallax, strict=True,
    ))
    bearings, flags = zip(*pairs, strict=True)
    for sample in range(1, math.ceil(travel / STEP) + 1):
        x, y, _ = pose_on_arc(curvature, direction * min(sample * STEP, travel))
        before, after = _bracket(bearings, math.atan2(y, x))
        if flags[before] or flags[after]:
            return True
    return False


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
    clearance = PolarClearance.from_envelope(envelope, z_score, margin)
    found = []
    for direction in (1, -1) if reverse else (1,):
        for curvature in curvatures:
            length = horizon if abs(curvature) < 1e-9 else min(horizon, math.pi / 2 / abs(curvature))
            travel, end = _clear_travel(clearance, curvature, direction, length)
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
    paths.extend(_three_turn_paths(a, b, d))
    return min(paths, key=lambda path: sum(path[1]))


def _three_turn_paths(a: float, b: float, distance: float) -> Iterator[tuple[str, tuple[float, float, float]]]:
    """The two Dubins words without a straight segment."""
    sines = math.sin(a) - math.sin(b)
    cosines = math.cos(a) - math.cos(b)
    base = 6 - distance * distance + 2 * math.cos(a - b)
    for word, side in (("RLR", 1), ("LRL", -1)):
        cosine = (base + 2 * distance * (side * sines)) / 8
        if abs(cosine) > 1:
            continue
        middle = (math.tau - math.acos(cosine)) % math.tau
        first = (side * a - math.atan2(cosines, distance - side * sines) + middle / 2) % math.tau
        yield word, (first, middle, (side * (a - b) - first + middle) % math.tau)


def path_to_pose(start: Pose, goal: Pose, radius: float) -> float:
    """Length of the shortest forward path from ``start`` to ``goal``, arriving at its heading."""
    return radius * sum(dubins(start, goal, radius)[1])


def path_to_point(start: Pose, point: tuple[float, float], radius: float) -> float:
    """Estimate forward travel to ``point`` with a turn followed by a straight tangent.

    This fast estimate lets arc search score many intermediate poses. A point
    inside a turning circle can have a shorter path with a change of curvature.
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
        turn = side * (tangent + side * math.pi / 2)
        turn = turn % math.tau if abs(turn) > 1e-9 else 0.0
        best = min(best, radius * turn + math.sqrt(distance * distance - radius * radius))
    return best if math.isfinite(best) else math.tau * radius


def to_go(pose: Pose, point: tuple[float, float], heading: float | None, radius: float,
          reverse_weight: float, *, moving: int = 0, cusp: float = 0.0) -> float:
    """Path length left from ``pose`` to ``point``: all forward, or all in reverse at ``reverse_weight``.

    With ``heading`` the path must arrive facing it.
    """
    backward = (pose[0], pose[1], pose[2] + math.pi)
    if heading is None:
        forward_cost = path_to_point(pose, point, radius)
        reverse_cost = path_to_point(backward, point, radius)
    else:
        forward_cost = path_to_pose(pose, (*point, heading), radius)
        reverse_cost = path_to_pose(backward, (*point, heading + math.pi), radius)
    return min(forward_cost + (cusp if moving < 0 else 0.0),
               reverse_weight * reverse_cost + (cusp if moving > 0 else 0.0))


def _batch_path_to_point(xs: np.ndarray, ys: np.ndarray, yaws: np.ndarray, *,
                         px: float, py: float, radius: float) -> np.ndarray:
    """Vectorized ``path_to_point`` over arrays of poses."""
    dx, dy = px - xs, py - ys
    cos, sin = np.cos(yaws), np.sin(yaws)
    lx, ly = dx * cos + dy * sin, -dx * sin + dy * cos
    best = np.full(xs.shape, np.inf, dtype=np.float64)
    for side in (1.0, -1.0):
        yc = ly - side * radius
        dist = np.hypot(lx, yc)
        valid = dist >= radius
        tangent = np.arctan2(yc, lx) - side * np.arccos(np.clip(radius / np.where(valid, dist, radius), -1.0, 1.0))
        turn = side * (tangent + side * math.pi / 2)
        turn = np.where(np.abs(turn) > 1e-9, np.mod(turn, math.tau), 0.0)
        cand = radius * turn + np.sqrt(np.maximum(dist * dist - radius * radius, 0.0))
        best = np.where(valid & (cand < best), cand, best)
    return np.where(np.isfinite(best), best, math.tau * radius)


def _batch_csc(d: np.ndarray, a: np.ndarray, b: np.ndarray) -> np.ndarray:
    sa, sb, ca, cb, cab = np.sin(a), np.sin(b), np.cos(a), np.cos(b), np.cos(a - b)
    best = np.full(d.shape, np.inf, dtype=np.float64)
    for sign in (1.0, -1.0):
        sq = 2.0 + d * d - 2.0 * cab + 2.0 * sign * d * (sa - sb)
        turn = np.arctan2(sign * (cb - ca), d + sign * (sa - sb))
        cand = np.mod(sign * (turn - a), math.tau) + np.sqrt(np.maximum(sq, 0.0)) + np.mod(sign * (b - turn), math.tau)
        best = np.where((sq >= 0.0) & (cand < best), cand, best)
    for sign in (1.0, -1.0):
        sq = -2.0 + d * d + 2.0 * cab + 2.0 * sign * d * (sa + sb)
        straight = np.sqrt(np.maximum(sq, 0.0))
        turn = np.arctan2(-sign * (ca + cb), d + sign * (sa + sb)) - np.arctan2(-2.0 * sign, straight)
        cand = np.mod(sign * (turn - a), math.tau) + straight + np.mod(sign * (turn - b), math.tau)
        best = np.where((sq >= 0.0) & (cand < best), cand, best)
    return best


def _batch_ccc(d: np.ndarray, a: np.ndarray, b: np.ndarray) -> np.ndarray:
    sines, cosines = np.sin(a) - np.sin(b), np.cos(a) - np.cos(b)
    base = 6.0 - d * d + 2.0 * np.cos(a - b)
    best = np.full(d.shape, np.inf, dtype=np.float64)
    for side in (1.0, -1.0):
        cos_m = (base + 2.0 * d * (side * sines)) / 8.0
        middle = np.mod(math.tau - np.arccos(np.clip(cos_m, -1.0, 1.0)), math.tau)
        first = np.mod(side * a - np.arctan2(cosines, d - side * sines) + middle / 2.0, math.tau)
        third = np.mod(side * (a - b) - first + middle, math.tau)
        cand = first + middle + third
        best = np.where((np.abs(cos_m) <= 1.0) & (cand < best), cand, best)
    return best


def _batch_dubins_length(xs: np.ndarray, ys: np.ndarray, yaws: np.ndarray, *,
                         gx: float, gy: float, gyaw: float, radius: float) -> np.ndarray:
    """Vectorized ``path_to_pose`` over arrays of poses."""
    dx, dy = gx - xs, gy - ys
    d = np.hypot(dx, dy) / radius
    theta = np.where(d > 1e-12, np.arctan2(dy, dx), 0.0)
    a, b = np.mod(yaws - theta, math.tau), np.mod(gyaw - theta, math.tau)
    return radius * np.minimum(_batch_csc(d, a, b), _batch_ccc(d, a, b))


def _batch_remaining(xs: np.ndarray, ys: np.ndarray, yaws: np.ndarray, directions: np.ndarray, *,
                     point: tuple[float, float], heading: float | None, radius: float,
                     reverse_weight: float, cusp: float,
                     position_tolerance: float, heading_tolerance: float) -> np.ndarray:
    px, py = point
    arrived = np.hypot(px - xs, py - ys) <= position_tolerance
    if heading is not None:
        arrived &= np.abs(np.remainder(heading - yaws, math.tau)) <= heading_tolerance
        fwd = _batch_dubins_length(xs, ys, yaws, gx=px, gy=py, gyaw=heading, radius=radius)
        rev = _batch_dubins_length(xs, ys, yaws + math.pi, gx=px, gy=py, gyaw=heading + math.pi, radius=radius)
    else:
        fwd = _batch_path_to_point(xs, ys, yaws, px=px, py=py, radius=radius)
        rev = _batch_path_to_point(xs, ys, yaws + math.pi, px=px, py=py, radius=radius)
    cost = np.minimum(fwd + np.where(directions < 0, cusp, 0.0),
                      reverse_weight * rev + np.where(directions > 0, cusp, 0.0))
    return np.where(arrived, 0.0, cost)


def _score_first_legs(
    usable: list[Arc], point: tuple[float, float], heading: float | None, *,
    radius: float, min_travel: float, reverse_weight: float, moving: int, cusp: float,
    position_tolerance: float, heading_tolerance: float,
) -> tuple[float, Arc]:
    min_sample = max(1, round(min_travel / STEP))
    xs, ys, yaws, dirs, costs, indices = [], [], [], [], [], []
    for arc_idx, arc in enumerate(usable):
        weight = reverse_weight if arc.direction < 0 else 1.0
        for sample in range(min_sample, round(arc.travel / STEP) + 1):
            px, py, pyaw = pose_on_arc(arc.curvature, arc.direction * sample * STEP)
            xs.append(px); ys.append(py); yaws.append(pyaw); dirs.append(arc.direction)
            costs.append(weight * sample * STEP); indices.append(arc_idx)
    rem = _batch_remaining(
        np.asarray(xs, dtype=np.float64), np.asarray(ys, dtype=np.float64),
        np.asarray(yaws, dtype=np.float64), np.asarray(dirs, dtype=np.int64),
        point=point, heading=heading, radius=radius, reverse_weight=reverse_weight, cusp=cusp,
        position_tolerance=position_tolerance, heading_tolerance=heading_tolerance,
    )
    best_per_arc = np.full(len(usable), np.inf, dtype=np.float64)
    np.minimum.at(best_per_arc, np.asarray(indices, dtype=np.intp), np.asarray(costs, dtype=np.float64) + rem)
    scored = [
        float(best_per_arc[i]) + (cusp if moving and arc.direction != moving else 0.0) + 1e-3 * abs(arc.curvature)
        for i, arc in enumerate(usable)
    ]
    chosen_idx = min(range(len(usable)), key=scored.__getitem__)
    return scored[chosen_idx], usable[chosen_idx]


def best_arc(candidates: list[Arc], point: tuple[float, float], heading: float | None, *, radius: float,
             min_travel: float, reverse_weight: float, moving: int = 0, cusp: float = 0.0,
             clearance: PolarClearance | None = None, position_tolerance: float = 0.0,
             heading_tolerance: float = 0.0) -> Arc | None:
    """The clear arc with the shortest path to the goal through some point of it.

    Each arc is scored at its best point at least ``min_travel`` along it: the
    travel to there plus the path left from there. Only the first moments of
    the arc are driven before the next decision, so an arc that would overshoot
    a turn later is not penalized for it. Changing direction from ``moving``
    costs ``cusp``, so a manoeuvre is carried through rather than dithered.
    """
    return _choose_arc(
        candidates, point, heading, radius=radius, min_travel=min_travel, reverse_weight=reverse_weight,
        moving=moving, cusp=cusp, clearance=clearance, position_tolerance=position_tolerance,
        heading_tolerance=heading_tolerance,
    )[1]


def _choose_arc(candidates: list[Arc], point: tuple[float, float], heading: float | None, *, radius: float,
                min_travel: float, reverse_weight: float, moving: int = 0, cusp: float = 0.0,
                clearance: PolarClearance | None = None, position_tolerance: float = 0.0,
                heading_tolerance: float = 0.0) -> tuple[float, Arc | None]:
    """``best_arc`` plus the cost it minimized. ``inf`` when nothing is drivable."""
    usable = [arc for arc in candidates if arc.travel >= min_travel]
    if not usable:
        return math.inf, None
    best, chosen = _score_first_legs(
        usable, point, heading, radius=radius, min_travel=min_travel, reverse_weight=reverse_weight,
        moving=moving, cusp=cusp, position_tolerance=position_tolerance, heading_tolerance=heading_tolerance,
    )
    arrived0 = math.hypot(*point) <= position_tolerance and (
        heading is None or abs(math.remainder(heading, math.tau)) <= heading_tolerance
    )
    here = 0.0 if arrived0 else to_go((0.0, 0.0, 0.0), point, heading, radius, reverse_weight, moving=moving, cusp=cusp)
    if clearance is None or best < here - STEP / 4 or (chosen.travel >= 4 * STEP and best <= here + STEP / 4):
        return best, chosen
    # Look for a second clear leg before committing to the first in a tight spot.
    leg_xs, leg_ys, leg_yaws, leg_dirs, leg_costs, leg_arcs = [], [], [], [], [], []
    for arc in usable:
        switch = cusp if moving and moving != arc.direction else 0.0
        for end, direction, travel_cost in _second_legs(arc, clearance, radius, reverse_weight, cusp):
            leg_xs.append(end[0]); leg_ys.append(end[1]); leg_yaws.append(end[2])
            leg_dirs.append(direction); leg_costs.append(travel_cost + switch); leg_arcs.append(arc)
    if leg_xs:
        leg_rem = _batch_remaining(
            np.asarray(leg_xs, dtype=np.float64), np.asarray(leg_ys, dtype=np.float64),
            np.asarray(leg_yaws, dtype=np.float64), np.asarray(leg_dirs, dtype=np.int64),
            point=point, heading=heading, radius=radius, reverse_weight=reverse_weight, cusp=cusp,
            position_tolerance=position_tolerance, heading_tolerance=heading_tolerance,
        )
        leg_totals = np.asarray(leg_costs, dtype=np.float64) + leg_rem
        min_idx = int(np.argmin(leg_totals))
        if float(leg_totals[min_idx]) < best:
            return float(leg_totals[min_idx]), leg_arcs[min_idx]
    return best, chosen


def _second_legs(arc: Arc, clearance: PolarClearance, radius: float, reverse_weight: float,
                 cusp: float) -> Iterator[tuple[Pose, int, float]]:
    """Clear continuations in the original envelope, with their two-leg travel cost."""
    first_weight = reverse_weight if arc.direction < 0 else 1.0
    for length in (STEP, 3 * STEP, 6 * STEP):
        if length > arc.travel + 1e-9:
            break
        start = pose_on_arc(arc.curvature, arc.direction * length)
        for direction in (arc.direction, -arc.direction):
            weight = reverse_weight if direction < 0 else 1.0
            first_cost = first_weight * length + (0.0 if direction == arc.direction else cusp)
            for curvature in (-1.0 / radius, 0.0, 1.0 / radius):
                for steps, pose in _continue_arc(clearance, start, curvature, direction):
                    yield pose, direction, first_cost + weight * steps * STEP


def _continue_arc(clearance: PolarClearance, start: Pose, curvature: float,
                  direction: int) -> Iterator[tuple[int, Pose]]:
    x, y, yaw = start
    cos, sin = math.cos(yaw), math.sin(yaw)
    for steps in range(1, 7):
        dx, dy, dyaw = pose_on_arc(curvature, direction * steps * STEP)
        end = (x + cos * dx - sin * dy, y + sin * dx + cos * dy, yaw + dyaw)
        if not clearance.allows(end[0], end[1]):
            break
        yield steps, end


def moving_direction(shared_memory: SharedMemory | None) -> int:
    """The direction of the latest applied command: 1 forward, -1 reverse, 0 stopped or unknown."""
    applications = read_control_applications(shared_memory)
    if not applications:
        return 0
    throttle = applications[-1].control.throttle
    return 1 if throttle > 0 else -1 if throttle < 0 else 0


def sweep_needs(contract: SpatialContract) -> tuple[EpistemicNeed, ...]:
    """The unexpired local surveys that can be served by an Ackermann arc."""
    return tuple(need for need in contract.needs if need.axis == "parallax_at"
                 and need.excitation == "rotational_sweep" and need.expires_at >= contract.frame_index
                 and need.max_closing_speed > 0.0 and abs(math.sin(need.bearing)) < 1e-6)


def sweep_command(contract: SpatialContract, need: EpistemicNeed, *, goal: tuple[float, float] | None,
                  creep: float) -> ProposedVehicleCommand:
    """Creep toward the survey bearing while turning the camera toward the navigation goal."""
    fix = contract.origin_fix
    direction = 1 if math.cos(need.bearing) > 0 else -1
    aim = (0.0, 0.0) if goal is None or fix is None else body_point(fix, *goal)
    if math.hypot(*aim) < STEP:
        # Turn into an observed flank when the axial ray is incomplete. If
        # both flanks are unknown, first extend the camera's central sightline.
        flank = max(((tau, bearing) for bearing, tau in zip(contract.envelope.bearings, contract.envelope.tau,
                                                           strict=True) if 0.0 < abs(bearing) < math.pi / 12),
                    default=(0.0, 0.0))
        turn = math.copysign(1.0, flank[1]) if flank[0] >= 0.1 else 0.0
    else:
        error = math.atan2(aim[1], direction * aim[0])
        turn = max(-1.0, min(1.0, error / 0.5))
    return ProposedVehicleCommand(steering=-direction * turn, throttle=direction * min(creep, need.max_closing_speed))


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
    z_score = NormalDist().inv_cdf(1.0 - eps)
    sampled = arcs(kinematics, contract.envelope, horizon=driving.horizon, count=driving.count,
                   z_score=z_score, reverse=True, margin=MARGIN)
    arc = best_arc(sampled, point, facing, radius=radius, min_travel=MIN_TRAVEL,
                   reverse_weight=driving.reverse_weight, moving=moving, cusp=driving.cusp,
                   clearance=PolarClearance.from_envelope(contract.envelope, z_score, MARGIN),
                   position_tolerance=driving.position_tolerance, heading_tolerance=driving.heading_tolerance)
    if arc is None:
        return None
    remaining = to_go((0.0, 0.0, 0.0), point, facing, radius, driving.reverse_weight)
    cruise = driving.cruise if arc.direction > 0 else driving.reverse_cruise
    throttle = min(cruise, max(driving.min_throttle, cruise * remaining / driving.slow_within))
    if crosses_zero_parallax(contract.envelope, arc.curvature, arc.direction, arc.travel):
        throttle = min(throttle, ZERO_PARALLAX_CAP)
    return command(arc, kinematics, throttle)


@dataclass(frozen=True)
class DockDrive:
    """A dock command and the direction it commits to. ``direction`` 0 means none."""

    command: ProposedVehicleCommand | None
    direction: int
    leg: Capture | None = None  # the terminal leg driven, when ``box`` was given and one was found
    reseed: bool = False  # the carried plan missed the box on the measurement; this leg was planned on it


def committed_arc(candidates: list[Arc], point: tuple[float, float], heading: float | None, *,
                  radius: float, driving: Driving, clearance: PolarClearance | None,
                  committed: int, dwell_complete: bool, moving_hint: int = 0) -> tuple[Arc | None, int]:
    """Hold an exploration leg while clear, then compare the two directions after dwell."""
    kwargs = dict(
        radius=radius, min_travel=MIN_TRAVEL, reverse_weight=driving.reverse_weight,
        clearance=clearance, position_tolerance=driving.position_tolerance,
        heading_tolerance=driving.heading_tolerance,
    )
    held = [arc for arc in candidates if arc.direction == committed and arc.travel >= MIN_TRAVEL]
    if not held:
        arc = best_arc(candidates, point, heading, moving=committed or moving_hint, cusp=driving.cusp, **kwargs)
        return arc, (0 if arc is None else arc.direction)
    if dwell_complete:
        opposite = [arc for arc in candidates if arc.direction == -committed and arc.travel >= MIN_TRAVEL]
        if opposite:
            opposite_cost, opposite_arc = _choose_arc(opposite, point, heading, cusp=driving.cusp, **kwargs)
            band = 2 * driving.cusp
            # A leg whose plan immediately doubles back pays the full release band.
            held_cost, _ = _choose_arc(held, point, heading, cusp=band, **kwargs)
            if opposite_cost + band < held_cost:
                return opposite_arc, -committed
    return best_arc(held, point, heading, moving=committed, cusp=driving.cusp, **kwargs), committed


def explore_drive(contract: SpatialContract, goal: tuple[float, float], driving: Driving, *, eps: float,
                  heading: float | None, committed: int, dwell_complete: bool,
                  moving_hint: int) -> tuple[ProposedVehicleCommand | None, int]:
    """Drive the chosen exploration leg at the usual travel throttle."""
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return None, 0
    point = body_point(fix, *goal)
    facing = None if heading is None else math.remainder(heading - fix.heading, math.tau)
    radius = kinematics.turn_radius
    z_score = NormalDist().inv_cdf(1.0 - eps)
    sampled = arcs(kinematics, contract.envelope, horizon=driving.horizon, count=driving.count,
                   z_score=z_score, reverse=True, margin=MARGIN)
    arc, direction = committed_arc(
        sampled, point, facing, radius=radius, driving=driving,
        clearance=PolarClearance.from_envelope(contract.envelope, z_score, MARGIN),
        committed=committed, dwell_complete=dwell_complete, moving_hint=moving_hint,
    )
    if arc is None:
        return None, 0
    remaining = to_go((0.0, 0.0, 0.0), point, facing, radius, driving.reverse_weight)
    cruise = driving.cruise if arc.direction > 0 else driving.reverse_cruise
    throttle = min(cruise, max(driving.min_throttle, cruise * remaining / driving.slow_within))
    if crosses_zero_parallax(contract.envelope, arc.curvature, arc.direction, arc.travel):
        throttle = min(throttle, ZERO_PARALLAX_CAP)
    return command(arc, kinematics, throttle), direction


def committed_dock_arc(candidates: list[Arc], point: tuple[float, float], heading: float | None, *,
                       radius: float, driving: Driving, clearance: PolarClearance | None,
                       committed: int, dwell_complete: bool, moving_hint: int = 0) -> tuple[Arc | None, int]:
    """Hold ``committed`` until the leg is blocked, or a finished dwell and a better opposite leg.

    Same-pose ``to_go`` changes by at most one cusp when only ``moving`` flips, so a
    release that compares those costs never clears two cusps. The comparison is the
    cost ``best_arc`` assigns after a distinct first leg, including a second leg when
    it looks, with ``moving`` left at 0 so that one-cusp term is not counted twice.
    Release only when ``best_leg(-d) + 2 * cusp < best_leg(d)``.
    """
    prefer = committed if committed else moving_hint
    kwargs = dict(
        radius=radius, min_travel=MIN_TRAVEL, reverse_weight=driving.reverse_weight, moving=prefer,
        cusp=driving.cusp, clearance=clearance, position_tolerance=driving.position_tolerance,
        heading_tolerance=driving.heading_tolerance,
    )
    usable = [arc for arc in candidates if arc.travel >= MIN_TRAVEL]
    held = [arc for arc in usable if arc.direction == committed] if committed else []
    if committed == 0 or not held:
        arc = best_arc(candidates, point, heading, **kwargs)
        return arc, (0 if arc is None else arc.direction)
    if dwell_complete:
        leg_kwargs = dict(
            radius=radius, min_travel=MIN_TRAVEL, reverse_weight=driving.reverse_weight, moving=0,
            cusp=driving.cusp, clearance=clearance, position_tolerance=driving.position_tolerance,
            heading_tolerance=driving.heading_tolerance,
        )
        held_cost = _choose_arc(held, point, heading, **leg_kwargs)[0]
        opposite = [arc for arc in usable if arc.direction == -committed]
        opposite_cost = math.inf if not opposite else _choose_arc(opposite, point, heading, **leg_kwargs)[0]
        if opposite_cost + 2 * driving.cusp < held_cost:
            arc = best_arc(opposite, point, heading, **leg_kwargs)
            return arc, (0 if arc is None else arc.direction)
    arc = best_arc(held, point, heading, **kwargs)
    return arc, (committed if arc is not None else 0)


@dataclass(frozen=True)
class StopBox:
    """The mission's nominal stop box around the origin and the radius where dock gives way to home."""

    position: float  # action-seconds
    heading: float  # radians
    limit: float  # action-seconds: dock_radius + dock_position


@dataclass(frozen=True)
class Capture:
    """A terminal leg: ``arc`` driven ``travel`` into the stop box, braking ``remaining`` from here.

    ``kind`` is "capture" for a leg that ends in the box, or "setup" for an outward first leg
    whose enumerated second leg ends in the box; ``end`` is that terminal body-frame pose and
    ``then`` the second leg's direction (0 for a capture).
    """

    arc: Arc
    travel: float
    remaining: float
    end: Pose
    kind: str
    then: int = 0


def _boxed(pose: Pose, point: tuple[float, float], heading: float | None, box: StopBox) -> bool:
    return math.hypot(pose[0] - point[0], pose[1] - point[1]) <= box.position and (
        heading is None or abs(math.remainder(pose[2] - heading, math.tau)) <= box.heading)


def _inside(pose: Pose, point: tuple[float, float], box: StopBox) -> bool:
    return math.hypot(pose[0] - point[0], pose[1] - point[1]) <= box.limit


def _capture_samples(arc: Arc, point: tuple[float, float], heading: float | None, box: StopBox,
                     lag_travel: float) -> Iterator[tuple[float, float, Pose]]:
    """Stop travels along ``arc`` whose end and braking point are both in the box."""
    for sample in range(1, round(arc.travel / STEP) + 1):
        travel = sample * STEP
        end = pose_on_arc(arc.curvature, arc.direction * travel)
        if not _inside(end, point, box):
            return
        brake = travel - lag_travel
        if brake < 0.0 or not _boxed(end, point, heading, box):
            continue
        if _boxed(pose_on_arc(arc.curvature, arc.direction * brake), point, heading, box):
            yield travel, brake, end


def terminal_capture(candidates: list[Arc], point: tuple[float, float], heading: float | None, *,
                     direction: int, box: StopBox, lag_travel: float, reverse_weight: float,
                     radius: float) -> Capture | None:
    """The cheapest clear arc in ``direction`` that ends, and brakes, inside the stop box.

    ``candidates`` are the sampled arcs, already cut where they leave the planned
    clearance. Only arcs of ``direction`` are rolled out. The roll-out end and the
    braking point, ``lag_travel`` earlier, must both lie in the box. Cost is the
    weighted travel plus ``to_go`` from the end to the origin pose, as ``best_arc``
    scores a point of an arc; ties go to the smaller, then the more negative curvature.
    """
    weight = reverse_weight if direction < 0 else 1.0
    found = [
        (weight * travel + to_go(end, point, heading, radius, reverse_weight, moving=direction),
         abs(arc.curvature), arc.curvature, travel, Capture(arc, travel, brake, end, "capture"))
        for arc in candidates if arc.direction == direction and arc.travel >= MIN_TRAVEL
        for travel, brake, end in _capture_samples(arc, point, heading, box, lag_travel)
    ]
    return min(found, key=lambda item: item[:4])[4] if found else None


def outward_setup(candidates: list[Arc], point: tuple[float, float], heading: float | None, *,
                  clearance: PolarClearance, radius: float, box: StopBox, lag_travel: float,
                  reverse_weight: float, cusp: float, moving: int) -> Capture | None:
    """A first leg after which a ``_second_legs`` continuation actually ends in the stop box.

    The first legs are the ``_second_legs`` lengths along the sampled arcs; the
    second leg is straight or full lock, as there. Every pose of both legs and the
    reaction travel past the second leg's end stay in the clearance and inside the
    dock limit. Cost is the two-leg travel plus cusps, as ``_second_legs`` counts it.
    """
    found = []
    for arc in candidates:
        if arc.travel < MIN_TRAVEL:
            continue
        switch = cusp if moving and moving != arc.direction else 0.0
        first_weight = reverse_weight if arc.direction < 0 else 1.0
        for length, start in _setup_starts(arc, point, box):
            for direction in (arc.direction, -arc.direction):
                weight = reverse_weight if direction < 0 else 1.0
                first_cost = first_weight * length + (0.0 if direction == arc.direction else cusp) + switch
                for curvature in (-1.0 / radius, 0.0, 1.0 / radius):
                    stop = _second_leg_stop(clearance, start, curvature, direction, point=point, heading=heading,
                                            box=box, lag_travel=lag_travel)
                    if stop is None:
                        continue
                    steps, end, brake = stop
                    # A cusp stops at the first leg's end; a continuing leg brakes only at the second's.
                    remaining = length if direction != arc.direction else length + brake
                    found.append((first_cost + weight * steps * STEP, length, abs(arc.curvature), arc.curvature,
                                  arc.direction, Capture(arc, length, remaining, end, "setup", direction)))
    return min(found, key=lambda item: item[:5])[5] if found else None


def _setup_starts(arc: Arc, point: tuple[float, float], box: StopBox) -> Iterator[tuple[float, Pose]]:
    """The ``_second_legs`` first-leg lengths along ``arc`` that are clear and inside the dock limit."""
    for length in (STEP, 3 * STEP, 6 * STEP):
        if length > arc.travel + 1e-9:
            return
        start = pose_on_arc(arc.curvature, arc.direction * length)
        if not _inside(start, point, box):
            return
        yield length, start


def _second_leg_stop(clearance: PolarClearance, start: Pose, curvature: float, direction: int, *,
                     point: tuple[float, float], heading: float | None, box: StopBox,
                     lag_travel: float) -> tuple[int, Pose, float] | None:
    """The first clear second-leg sample whose end and braking point are in the box, inside the limit."""
    for steps, end in _continue_arc(clearance, start, curvature, direction):
        if not _inside(end, point, box):
            return None
        brake = steps * STEP - lag_travel
        if brake >= 0.0 and _boxed(end, point, heading, box) and _boxed(
                _along(start, curvature, direction * brake), point, heading, box):
            return steps, end, brake
    return None


def _along(start: Pose, curvature: float, travel: float) -> Pose:
    x, y, yaw = start
    dx, dy, dyaw = pose_on_arc(curvature, travel)
    cos, sin = math.cos(yaw), math.sin(yaw)
    return x + cos * dx - sin * dy, y + sin * dx + cos * dy, yaw + dyaw


def held_setup(candidates: list[Arc], held: Capture, progress: float, *, point: tuple[float, float],
               heading: float | None, box: StopBox, lag_travel: float,
               clearance: PolarClearance, radius: float) -> Capture | None:
    """The rest of a setup first leg in force, while its arc is still clear for what is left."""
    left = held.travel - progress
    if left < STEP / 2:
        return None
    arc = next((arc for arc in candidates if arc.direction == held.arc.direction
                and abs(arc.curvature - held.arc.curvature) < 1e-9 and arc.travel + 1e-9 >= left), None)
    if arc is None:
        return None
    for step in range(1, math.ceil(left / STEP) + 1):
        if not _inside(pose_on_arc(arc.curvature, arc.direction * min(step * STEP, left)), point, box):
            return None
    start = pose_on_arc(arc.curvature, arc.direction * left)
    for curvature in (-1.0 / radius, 0.0, 1.0 / radius):
        stop = _second_leg_stop(clearance, start, curvature, held.then, point=point, heading=heading,
                                box=box, lag_travel=lag_travel)
        if stop is not None:
            _, end, brake = stop
            remaining = left if held.then != arc.direction else left + brake
            return Capture(arc, left, remaining, end, "setup", held.then)
    return None


def terminal_leg(candidates: list[Arc], point: tuple[float, float], heading: float | None, *,
                 committed: int, box: StopBox, lag_travel: float, clearance: PolarClearance, radius: float,
                 driving: Driving, moving: int, held: Capture | None = None, progress: float = 0.0) -> Capture | None:
    """A capture in the committed direction, else an outward setup near the box, else None.

    Nothing is planned once the body is in the box: the mission decides the stop there.
    A ``held`` setup is driven to its first-leg length, then its second leg's direction is
    the one a capture is sought in.
    """
    if _boxed((0.0, 0.0, 0.0), point, heading, box):
        return None
    direction = committed or moving
    if held is not None and held.kind == "setup":
        rest = held_setup(candidates, held, progress, point=point, heading=heading, box=box,
                          lag_travel=lag_travel, clearance=clearance, radius=radius)
        if rest is not None:
            return rest
        direction = held.then or direction
    if direction:
        capture = terminal_capture(candidates, point, heading, direction=direction, box=box,
                                   lag_travel=lag_travel, reverse_weight=driving.reverse_weight, radius=radius)
        if capture is not None:
            return capture
    if math.hypot(*point) > box.limit:
        return None
    return outward_setup(candidates, point, heading, clearance=clearance, radius=radius, box=box,
                         lag_travel=lag_travel, reverse_weight=driving.reverse_weight, cusp=driving.cusp,
                         moving=committed or moving)


def dock_drive(contract: SpatialContract, goal: tuple[float, float], driving: Driving, *, eps: float,
               heading: float | None, committed: int, dwell_complete: bool, reaction: float,
               moving_hint: int = 0, box: StopBox | None = None, held: Capture | None = None,
               progress: float = 0.0, live: tuple[tuple[float, float], float | None] | None = None,
               motion: tuple[float, float] | None = None) -> DockDrive:
    """``drive_toward`` for dock: a committed leg and a throttle that may fall below 0.15.

    With ``box``, a terminal leg into the stop box (``terminal_leg``) takes precedence
    over the committed-leg comparison; without one the existing choice is unchanged.
    ``goal`` is the carried dock reference, which holds a leg through registration
    jitter. ``live`` is the same goal and heading on the current measurement: a
    terminal leg whose end or braking pose no longer reaches the box there is
    released, and the leg is planned again on the measurement (``DockDrive.reseed``).
    ``motion`` is the applied command still in force, ``(steering, signed throttle)``, or None when unknown.
    """
    fix, kinematics = contract.origin_fix, contract.kinematics
    if fix is None or kinematics is None:
        return DockDrive(None, 0)
    point = body_point(fix, *goal)
    facing = None if heading is None else math.remainder(heading - fix.heading, math.tau)
    radius = kinematics.turn_radius
    z_score = NormalDist().inv_cdf(1.0 - eps)
    sampled = arcs(kinematics, contract.envelope, horizon=driving.horizon, count=driving.count,
                   z_score=z_score, reverse=True, margin=MARGIN)
    clearance = PolarClearance.from_envelope(contract.envelope, z_score, MARGIN)
    reseed = False
    if box is not None:
        driven, point, facing, reseed = _terminal_drive(
            contract, sampled, (point, facing), driving, reaction=reaction, held=held, progress=progress,
            live=None if live is None else _frame(fix, live),
            committed=committed, box=box, clearance=clearance, radius=radius, moving=moving_hint, motion=motion,
        )
        if driven is not None:
            return driven
        committed, dwell_complete = _after_setup(held, committed, dwell_complete)
    arc, direction = committed_dock_arc(
        sampled, point, facing, radius=radius, driving=driving, clearance=clearance,
        committed=committed, dwell_complete=dwell_complete, moving_hint=moving_hint,
    )
    if arc is None:
        return DockDrive(None, 0, reseed=reseed)
    throttle = dock_throttle(driving.cruise if arc.direction > 0 else driving.reverse_cruise, driving.slow_within,
                             to_go((0.0, 0.0, 0.0), point, facing, radius, driving.reverse_weight), reaction)
    if crosses_zero_parallax(contract.envelope, arc.curvature, arc.direction, arc.travel):
        throttle = min(throttle, ZERO_PARALLAX_CAP)
    if box is not None and _no_usable_arc(sampled, committed) and not _turns_back_inside(
            arc, point, box, reaction * driving.cruise):
        direction = 0
    return DockDrive(command(arc, kinematics, throttle), direction, reseed=reseed)


def _turns_back_inside(arc: Arc, point: tuple[float, float], box: StopBox, reach: float) -> bool:
    """Whether ``arc``, driven its clear travel up to ``reach``, stays inside the dock limit at every STEP.

    ``dock_drive`` passes the reaction travel: a fallback committed now can still be braked,
    and turned back, inside the limit. One that cannot is not committed and is re-planned.
    """
    travel = min(arc.travel, reach)
    steps = max(1, math.ceil(travel / STEP))
    return all(_inside(pose_on_arc(arc.curvature, arc.direction * min(step * STEP, travel)), point, box)
               for step in range(1, steps + 1))


def _terminal_drive(contract: SpatialContract, sampled: list[Arc], carried: tuple[tuple[float, float], float | None],
                    driving: Driving, *, reaction: float, held: Capture | None, progress: float,
                    live: tuple[tuple[float, float], float | None] | None, motion: tuple[float, float] | None,
                    **plan) -> tuple[DockDrive | None, tuple[float, float], float | None, bool]:
    """The terminal leg's drive, or None for the committed-leg fallback, and the goal it was planned on."""
    plan.update(lag_travel=reaction * driving.cruise, driving=driving)
    leg = terminal_leg(sampled, *carried, held=held, progress=progress, **plan)
    leg, point, facing, reseed = _checked_on_measurement(leg, sampled, carried, live, plan)
    kinematics = contract.kinematics
    settled = leg is not None and kinematics is not None and drives_leg(leg, motion, kinematics, driving.count)
    throttle = 0.0 if leg is None else _terminal_throttle(leg, driving, reaction, contract.envelope, settled=settled)
    if leg is not None and throttle > 0.0 and kinematics is not None:
        drive = DockDrive(command(leg.arc, kinematics, throttle), leg.arc.direction, leg, reseed)
        return drive, point, facing, reseed
    return None, point, facing, reseed


def _checked_on_measurement(leg: Capture | None, sampled: list[Arc], carried: tuple[tuple[float, float], float | None],
                            measured: tuple[tuple[float, float], float | None] | None,
                            plan: dict) -> tuple[Capture | None, tuple[float, float], float | None, bool]:
    """``leg`` on the carried goal while it ``reaches_box`` on the measured one, else a leg planned there.

    A leg planned on the measurement replaces the carried one only in the same direction: one
    measurement does not reverse the leg in force, so that direction is searched on the
    measurement before a reversing leg is given up. A leg that fails on the measurement is never
    driven: with no validated replacement it is released (None) and the fallback is ranked on the
    measurement, but the reseed flag stays False: only a replacement that is driven writes the
    measured offset, so an empty search leaves the carried reference in place.
    Returns the leg, the goal and heading the drive is ranked on, and whether a measured leg replaces the carried one.
    """
    if leg is None or measured is None or reaches_box(
            leg, *measured, box=plan["box"], lag_travel=plan["lag_travel"], clearance=plan["clearance"],
            radius=plan["radius"]):
        return leg, *carried, False
    # The carried plan misses the box from the measured pose: plan a new leg there.
    replanned = terminal_leg(sampled, *measured, **plan)
    if replanned is not None and replanned.arc.direction != leg.arc.direction:
        driving = plan["driving"]
        replanned = terminal_capture(sampled, *measured, direction=leg.arc.direction, box=plan["box"],
                                     lag_travel=plan["lag_travel"], reverse_weight=driving.reverse_weight,
                                     radius=plan["radius"])
    if replanned is None:
        return None, *measured, False
    return replanned, *measured, True


def _frame(fix: OriginFix, live: tuple[tuple[float, float], float | None]) -> tuple[tuple[float, float], float | None]:
    """``live`` goal and heading in the body frame ``dock_drive`` plans in."""
    (x, z), heading = live
    return body_point(fix, x, z), None if heading is None else math.remainder(heading - fix.heading, math.tau)


def reaches_box(leg: Capture, point: tuple[float, float], heading: float | None, *, box: StopBox, lag_travel: float,
                clearance: PolarClearance, radius: float) -> bool:
    """Whether ``leg`` still ends, and brakes, in the stop box around ``point``.

    A capture's end and braking pose must both be boxed. A setup must leave a
    clear ``_second_leg_stop`` from its first-leg end, as ``outward_setup`` requires.
    """
    arc = leg.arc
    if leg.kind == "capture":
        return (_boxed(pose_on_arc(arc.curvature, arc.direction * leg.travel), point, heading, box)
                and _boxed(pose_on_arc(arc.curvature, arc.direction * leg.remaining), point, heading, box))
    start = pose_on_arc(arc.curvature, arc.direction * leg.travel)
    return any(_second_leg_stop(clearance, start, curvature, leg.then, point=point, heading=heading, box=box,
                                lag_travel=lag_travel) is not None
               for curvature in (-1.0 / radius, 0.0, 1.0 / radius))


def _no_usable_arc(sampled: list[Arc], committed: int) -> bool:
    """A committed direction with no arc of at least ``MIN_TRAVEL``: its fallback leg is re-planned next decision."""
    return committed != 0 and not any(arc.direction == committed and arc.travel >= MIN_TRAVEL for arc in sampled)


def drives_leg(leg: Capture, motion: tuple[float, float] | None, kinematics: Kinematics, count: int) -> bool:
    """Whether the applied command in force already drives ``leg``'s arc, at the planner's resolution.

    Until the next decision acts, the body keeps the applied ``(steering, signed throttle)``. It
    drives the leg when its throttle has the leg's sign and its steering is within one sampled
    curvature (``count`` samples across the yaw-rate range) of the leg's steering: adjacent
    samples are what the planner alternates between. Unknown motion does not drive the leg.
    """
    if motion is None:
        return False
    steering, throttle = motion
    if throttle * leg.arc.direction <= 0.0:
        return False
    step = (kinematics.yaw_rate_left + kinematics.yaw_rate_right) / max(count - 1, 1)
    own = steering_for_curvature(leg.arc.curvature, kinematics)
    width = max(abs(steering_for_curvature(leg.arc.curvature + delta, kinematics) - own) for delta in (-step, step))
    return abs(steering - own) <= width + 1e-9


def _terminal_throttle(leg: Capture, driving: Driving, reaction: float, envelope: ClearanceEnvelope, *,
                       settled: bool = False) -> float:
    """The terminal leg's speed on the distance to its braking point, floored under every cap.

    A capture with a measured reaction is certified: its end and its braking point, the
    reaction travel earlier, are both in the stop box. When the applied command in force
    already drives it (``settled``, see ``drives_leg``), the reaction interval moves along
    that arc, so it drives at the fastest speed the caps allow, ``min(cruise, remaining /
    reaction)``: the travel until the next decision acts ends at or before the braking point.
    The comfort ramp is dropped there. A capture entered across a cusp or a steering change,
    a setup, or a capture without a measured reaction keeps ``dock_throttle``.
    The ``min_throttle`` floor lifts the ramp only, never above cruise or the reaction law;
    the zero-parallax cap applies last.
    """
    cruise = driving.cruise if leg.arc.direction > 0 else driving.reverse_cruise
    law = leg.remaining / reaction if reaction > 0.0 else cruise
    if leg.kind == "capture" and reaction > 0.0 and settled:
        speed = min(cruise, law)
    else:
        speed = dock_throttle(cruise, driving.slow_within, leg.remaining, reaction)
    throttle = max(speed, min(driving.min_throttle, law, cruise))
    if crosses_zero_parallax(envelope, leg.arc.curvature, leg.arc.direction, leg.travel):
        throttle = min(throttle, ZERO_PARALLAX_CAP)
    return throttle


def _after_setup(held: Capture | None, committed: int, dwell_complete: bool) -> tuple[int, bool]:
    """The setup's first leg ended and its second leg found no capture from the pose reached.

    The plan that justified the setup's direction is spent, so the commit is released at
    that endpoint: neither the first leg's direction nor the second's is held, and the
    uncommitted ``best_arc`` choice (with the motion hint's cusp) picks the next leg.
    """
    if held is not None and held.kind == "setup" and held.then:
        return 0, False
    return committed, dwell_complete


def command(arc: Arc, kinematics: Kinematics, throttle: float) -> ProposedVehicleCommand:
    """Steering and throttle that drive ``arc``; steering -1 is full left."""
    return ProposedVehicleCommand(steering=steering_for_curvature(arc.curvature, kinematics),
                                  throttle=arc.direction * abs(throttle))


def steering_for_curvature(curvature: float, kinematics: Kinematics) -> float:
    """Invert the calibrated samples in harness steering order, including any measured trim."""
    curve = kinematics.steering_curve
    if len(curve) >= 2:
        index = bisect_left(curve, -curvature, key=lambda yaw: -yaw)
        upper = max(1, min(len(curve) - 1, index))
        left, right = curve[upper - 1], curve[upper]
        fraction = (left - curvature) / (left - right) if left != right else 0.0
        steering = -1.0 + 2.0 * (upper - 1 + fraction) / (len(curve) - 1)
    else:
        full_lock = kinematics.yaw_rate_left if curvature >= 0 else kinematics.yaw_rate_right
        steering = -curvature / full_lock + kinematics.trim
    return max(-1.0, min(1.0, steering))


def steering_curvature(steering: float, kinematics: Kinematics) -> float:
    """Roll out the same calibrated response used to select the steering command."""
    curve = kinematics.steering_curve
    if len(curve) >= 2:
        index = (max(-1.0, min(1.0, steering)) + 1.0) * (len(curve) - 1) / 2.0
        lower = min(int(index), len(curve) - 2)
        fraction = index - lower
        return curve[lower] + fraction * (curve[lower + 1] - curve[lower])
    offset = steering - kinematics.trim
    return -offset * (kinematics.yaw_rate_left if offset <= 0 else kinematics.yaw_rate_right)
