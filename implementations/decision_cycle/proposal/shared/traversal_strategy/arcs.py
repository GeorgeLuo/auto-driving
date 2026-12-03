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
    usable = [arc for arc in candidates if arc.travel >= min_travel]
    if not usable:
        return None

    def remaining(pose: Pose, direction: int) -> float:
        distance = math.hypot(point[0] - pose[0], point[1] - pose[1])
        if distance <= position_tolerance and (
            heading is None or abs(math.remainder(heading - pose[2], math.tau)) <= heading_tolerance
        ):
            return 0.0
        return to_go(pose, point, heading, radius, reverse_weight, moving=direction, cusp=cusp)

    def cost(arc: Arc) -> float:
        weight = reverse_weight if arc.direction < 0 else 1.0
        best = math.inf
        for sample in range(max(1, round(min_travel / STEP)), round(arc.travel / STEP) + 1):
            pose = pose_on_arc(arc.curvature, arc.direction * sample * STEP)
            best = min(best, weight * sample * STEP + remaining(pose, arc.direction))
        switch = cusp if moving and arc.direction != moving else 0.0
        return best + switch + 1e-3 * abs(arc.curvature)

    best, chosen = min(((cost(arc), arc) for arc in usable), key=lambda scored: scored[0])
    here = remaining((0.0, 0.0, 0.0), moving)
    improves = best < here - STEP / 4
    continues = chosen.travel >= 4 * STEP and best <= here + STEP / 4
    if clearance is None or improves or continues:
        return chosen

    # The shortest open-space continuation can start by driving into a wall.
    # Look for a second clear leg before committing to the first in a tight spot.
    for arc in usable:
        switch = cusp if moving and moving != arc.direction else 0.0
        for end, direction, travel_cost in _second_legs(arc, clearance, radius, reverse_weight, cusp):
            total = travel_cost + switch + remaining(end, direction)
            if total < best:
                best, chosen = total, arc
    return chosen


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
