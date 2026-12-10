"""Covariance-independent bound for a graph-pose dock stop.

Fresh ray registration stays the primary stop. A graph pose may stop only as a
fallback, and only when ``d + B_pos`` and ``|h| + B_hdg`` still fit inside the
strict stop grade. The bound does not read pose covariance: that covariance is
under-dispersed relative to truth, so it is not a guard.

The numeric terms are the registration gate and the published odometry model.
``test_dock_guard.py`` locks them to those modules. ``ODOM_BOUND_SCALE`` is not
a literal in ``motion.py``: ``integrate`` stores variance = std², and the
contract takes twice that 1-sigma model as a coherent L1 bound.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

# registration.MATCH_DISTANCE, and that gate divided by keyframe.CAPTURE_RADIUS.
RAY_POSITION_GATE = 0.12
RAY_HEADING_GATE = 0.12
# motion.ODOMETRY_TRANSLATION_FLOOR / _DRIFT and ODOMETRY_HEADING_FLOOR / _DRIFT.
ODOM_POS_FLOOR = 0.0005
ODOM_POS_DRIFT = 0.02
ODOM_HDG_FLOOR = 0.001
ODOM_HDG_DRIFT = 0.03
# Twice the 1-sigma odometry model. Not a named constant in motion.py.
ODOM_BOUND_SCALE = 2.0
# evaluation.CRITERIA position and heading. Not imported: strategy cannot see the benchmark.
GRADE_POSITION = 0.34
GRADE_HEADING = 0.50


@dataclass(frozen=True)
class Pose2:
    x: float
    z: float
    h: float


@dataclass(frozen=True)
class GraphAnchor:
    """Ray fix that opened this fallback, and graph motion since then."""

    ray: Pose2
    envelope0: Pose2 | None
    k: int
    length: float
    turn: float
    previous: Pose2


@dataclass(frozen=True)
class GuardView:
    """One graph tick the stop guard considered. Truth is filled in offline."""

    d: float
    abs_h: float
    b_pos: float
    b_hdg: float
    delta_pos: float
    delta_hdg: float
    length: float
    turn: float
    k: int
    slip: float
    guard_pass: bool
    stopped: bool
    gx: float
    gz: float
    gh: float
    rx: float
    rz: float
    rh: float
    ex: float | None
    ez: float | None
    eh: float | None
    e0x: float | None
    e0z: float | None
    e0h: float | None
    cx: float | None = None
    cz: float | None = None
    ch: float | None = None
    d_c: float | None = None
    abs_h_c: float | None = None
    b_pos_c: float | None = None
    pass_c: bool = False
    basis: str | None = None

    def as_trace(self) -> dict[str, float | int | bool | str | None]:
        return {
            "d": self.d, "abs_h": self.abs_h, "B_pos": self.b_pos, "B_hdg": self.b_hdg,
            "delta_pos": self.delta_pos, "delta_hdg": self.delta_hdg, "L": self.length,
            "Theta": self.turn, "k": self.k, "slip": self.slip, "guard_pass": self.guard_pass,
            "stopped": self.stopped, "gx": self.gx, "gz": self.gz, "gh": self.gh,
            "rx": self.rx, "rz": self.rz, "rh": self.rh, "ex": self.ex, "ez": self.ez,
            "eh": self.eh, "e0x": self.e0x, "e0z": self.e0z, "e0h": self.e0h,
            "cx": self.cx, "cz": self.cz, "ch": self.ch, "d_c": self.d_c,
            "abs_h_c": self.abs_h_c, "B_pos_c": self.b_pos_c, "pass_c": self.pass_c,
            "basis": self.basis,
        }


def fresh_anchor(ray_x: float, ray_z: float, ray_h: float, envelope: Pose2 | None) -> GraphAnchor:
    """Reset on a fresh ray registration inside the dock radius."""
    ray = Pose2(ray_x, ray_z, ray_h)
    previous = ray if envelope is None else envelope
    return GraphAnchor(ray=ray, envelope0=envelope, k=0, length=0.0, turn=0.0, previous=previous)


def accumulate_graph(anchor: GraphAnchor, graph: Pose2) -> GraphAnchor:
    """Add one fallback tick of graph travel and turn."""
    step = math.hypot(graph.x - anchor.previous.x, graph.z - anchor.previous.z)
    turn = abs(math.remainder(graph.h - anchor.previous.h, math.tau))
    return GraphAnchor(
        ray=anchor.ray, envelope0=anchor.envelope0, k=anchor.k + 1,
        length=anchor.length + step, turn=anchor.turn + turn, previous=graph,
    )


def residual(graph: Pose2, ray: Pose2, envelope: Pose2 | None, envelope0: Pose2 | None) -> tuple[float, float]:
    """Ray-to-graph disagreement after removing envelope motion since the anchor.

    With no envelope pose the residual is the raw ray-to-graph gap.
    """
    if envelope is None or envelope0 is None:
        return (math.hypot(graph.x - ray.x, graph.z - ray.z),
                abs(math.remainder(graph.h - ray.h, math.tau)))
    dx = (graph.x - ray.x) - (envelope.x - envelope0.x)
    dz = (graph.z - ray.z) - (envelope.z - envelope0.z)
    dh = math.remainder((graph.h - ray.h) - math.remainder(envelope.h - envelope0.h, math.tau), math.tau)
    return math.hypot(dx, dz), abs(dh)


def graph_bound(*, delta_pos: float, delta_hdg: float, k: int, length: float, turn: float,
                 slip: float) -> tuple[float, float]:
    """``(B_pos, B_hdg)`` from the registration gate, the residual, and odometry."""
    b_hdg = RAY_HEADING_GATE + delta_hdg + ODOM_BOUND_SCALE * (
        k * ODOM_HDG_FLOOR + (ODOM_HDG_DRIFT + slip) * turn
    )
    b_pos = RAY_POSITION_GATE + delta_pos + ODOM_BOUND_SCALE * (
        k * ODOM_POS_FLOOR + (ODOM_POS_DRIFT + slip) * length
    ) + length * b_hdg
    return b_pos, b_hdg


def headroom_ok(distance: float, abs_heading: float, b_pos: float, b_hdg: float) -> bool:
    """True when the reported pose plus the bound still sits inside the strict grade."""
    return distance + b_pos <= GRADE_POSITION and abs_heading + b_hdg <= GRADE_HEADING


def consider(anchor: GraphAnchor, graph: Pose2, envelope: Pose2 | None, slip: float, *,
             stopped: bool = False) -> GuardView:
    """Evaluate the guard on an already-accumulated anchor."""
    delta_pos, delta_hdg = residual(graph, anchor.ray, envelope, anchor.envelope0)
    b_pos, b_hdg = graph_bound(
        delta_pos=delta_pos, delta_hdg=delta_hdg, k=anchor.k, length=anchor.length, turn=anchor.turn, slip=slip,
    )
    distance = math.hypot(graph.x, graph.z)
    abs_heading = abs(math.remainder(graph.h, math.tau))
    e0 = anchor.envelope0
    cx = cz = ch = d_c = abs_h_c = b_pos_c = None
    pass_c = False
    if envelope is not None and e0 is not None:
        cx = anchor.ray.x + (envelope.x - e0.x)
        cz = anchor.ray.z + (envelope.z - e0.z)
        ch = anchor.ray.h + math.remainder(envelope.h - e0.h, math.tau)
        d_c, abs_h_c = math.hypot(cx, cz), abs(math.remainder(ch, math.tau))
        # The carried pose absorbs the translation residual. The heading bound
        # still accounts for the frame offset, including its translation lever.
        b_pos_c = b_pos - delta_pos
        pass_c = headroom_ok(d_c, abs_h_c, b_pos_c, b_hdg)
    return GuardView(
        d=distance, abs_h=abs_heading, b_pos=b_pos, b_hdg=b_hdg, delta_pos=delta_pos, delta_hdg=delta_hdg,
        length=anchor.length, turn=anchor.turn, k=anchor.k, slip=slip,
        guard_pass=headroom_ok(distance, abs_heading, b_pos, b_hdg), stopped=stopped,
        gx=graph.x, gz=graph.z, gh=graph.h, rx=anchor.ray.x, rz=anchor.ray.z, rh=anchor.ray.h,
        ex=None if envelope is None else envelope.x, ez=None if envelope is None else envelope.z,
        eh=None if envelope is None else envelope.h,
        e0x=None if e0 is None else e0.x, e0z=None if e0 is None else e0.z, e0h=None if e0 is None else e0.h,
        cx=cx, cz=cz, ch=ch, d_c=d_c, abs_h_c=abs_h_c, b_pos_c=b_pos_c, pass_c=pass_c,
    )
