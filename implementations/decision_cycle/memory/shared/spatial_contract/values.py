"""The spatial contract and its parts.

Every quantity is in action-seconds, turn radii, radians or a probability.
Nothing here names a pixel, a focal length or a metre, so a plugin that reads
only the contract cannot depend on the camera. Tier 1, the place graph, is for
choosing where to go. Tier 2, the clearance envelope with the body's
kinematics, contacts and epistemic flags, is for choosing how to move.

Positions and headings are in the frame of place 0: x along its heading, z to
its left, headings counterclockwise. A bearing in the envelope is relative to
the body's heading and a portal's bearing to its first place's heading; both
are counterclockwise, so positive is to the left.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Literal

from implementations.decision_cycle.shared.units import (
    ActionSeconds,
    Milliseconds,
    Nats,
    Normalized,
    PerActionSecond,
    PoseCovariance,
    Probability,
    Radians,
    RadiansPerActionSecond,
    Ratio,
    Ticks,
    TurnRadii,
)

# How a bearing's clearance is known: verified by multi-frame parallax, assumed from the
# single-frame prior, verified by a confirmed contact, or not known at all.
Provenance = Literal["parallax_verified", "prior_only", "contact_verified", "abstain"]
FrontierKind = Literal["occlusion_jump", "open_sector"]
# A frontier leaves the open set only when visited, proven closed or proven unreachable.
# Repeated failed approaches leave it unresolved, which still counts against coverage.
FrontierStatus = Literal["open", "closed", "unreachable", "unresolved"]
# Why a frontier left the open set, or why its identity left the raster.
# attempt_horizon is a failure budget firing while a positive-gain view remains: c2299918's
# counter, or the per-viewpoint stand budget with unbanned candidates that still gain.
FrontierClosureKind = Literal[
    "viewpoints_exhausted", "unreachable", "observed_closed", "identity_lost", "attempt_horizon",
]
ContactStatus = Literal["suspected", "confirmed"]
ContactKind = Literal["bump", "stall", "wedge", "motion_mismatch", "probe_contact"]
CalibrationAxis = Literal["optical_f", "optical_k1", "horizon_pitch", "yaw_rate_asym", "speed_scale"]
NeedAxis = Literal[CalibrationAxis, "parallax_at"]
Excitation = Literal["arc", "speed_variation", "lateral_baseline", "rotational_sweep", "contact_probe"]
Urgency = Literal["advisory", "moderate_speed", "required_before_commit"]


@dataclass(frozen=True)
class Place:
    """A visited local basin, anchored by its loop-closed pose."""

    place_id: str
    x: ActionSeconds
    z: ActionSeconds
    heading: Radians
    covariance: PoseCovariance
    survey: tuple[Probability, ...]  # how completely each direction around it has been seen
    is_origin: bool


@dataclass(frozen=True)
class Portal:
    """A passable opening or open flank between two places."""

    portal_id: str
    places: tuple[str, str]
    width: TurnRadii
    width_sigma: TurnRadii
    bearing: Radians  # from the first place toward the second
    passability: Probability  # lowered online when an attempted passage pinches
    attempts: int
    pinch_events: int
    contact_blocks: int  # confirmed contacts while attempting it
    blocked_belief: Probability
    blacklist_until: Ticks


@dataclass(frozen=True)
class Frontier:
    """Unseen space next to free space, ranked by gain and reach.

    A forward-facing camera sees a frontier only when it faces it, so a
    frontier says where to stand and which way to look. Its reach cost includes
    the turn a car-like body needs to face that way.
    """

    frontier_id: str
    anchor: str  # the place it extends, which a route reaches it through
    x: ActionSeconds  # where to drive to: its reachable point nearest the body
    z: ActionSeconds
    facing: Radians  # the heading to face at that point to see past it
    kind: FrontierKind
    expected_gain: Nats
    reach_cost: ActionSeconds
    reach_sigma: ActionSeconds
    status: FrontierStatus
    failed_attempts: int
    blacklist_until: Ticks


@dataclass(frozen=True)
class FrontierClosure:
    """One frontier retirement. Telemetry only: strategy does not read it.

    ``retained_support_tau2`` is ``retained_support_cells * resolution**2`` in the
    grid's own length unit. The keyframe grid is already in action-seconds, so
    that product is an area in τ². It is not scaled by a second speed.
    """

    frontier_id: str
    closure_kind: FrontierClosureKind
    retained_support_cells: int
    retained_support_tau2: float
    unbanned_candidates: int


@dataclass(frozen=True)
class PlaceGraph:
    """Tier 1. Empty until the first place is anchored."""

    places: tuple[Place, ...] = ()
    portals: tuple[Portal, ...] = ()
    frontiers: tuple[Frontier, ...] = ()
    current_place: str | None = None
    last_safe_place: str | None = None  # the latest place whose surroundings were verified
    accepted_closures: int = 0
    # This tick's retirements, the most recent batch, and the decision that built them.
    # A reused graph keeps the old frame so a trace can emit each retirement once.
    frontier_closures: tuple[FrontierClosure, ...] = ()
    last_frontier_closures: tuple[FrontierClosure, ...] = ()
    frontier_closure_frame: int = -1


@dataclass(frozen=True)
class ClearanceEnvelope:
    """Free space around the body, by bearing. Empty means unknown in every direction.

    ``tau`` is how far the body, footprint included, can travel straight along
    a bearing before it would touch a boundary. Plan on ``tau`` minus a
    multiple of ``sigma``, never on ``tau`` alone. A thin
    hazard is a narrow persistent obstacle, such as a furniture leg, kept at its
    own bearing rather than smoothed away.
    """

    bearings: tuple[Radians, ...] = ()
    tau: tuple[ActionSeconds, ...] = ()
    sigma: tuple[ActionSeconds, ...] = ()  # calibrated: already multiplied by sigma_scale
    provenance: tuple[Provenance, ...] = ()
    thin_hazard: tuple[bool, ...] = ()
    zero_parallax: tuple[bool, ...] = ()  # seen without baseline: slow down until parallax resolves it
    sigma_scale: Ratio = 1.0  # the conformal quantile applied to sigma


@dataclass(frozen=True)
class Kinematics:
    """The body's live control-to-motion response, for prediction and steering inversion.

    Yaw rates are magnitudes at full lock. Commands use the harness's signs:
    steering -1 is full left (counterclockwise) and +1 full right. Yaw rate
    need not be linear in steering: an Ackermann linkage turns as the tangent of
    the wheel angle, so half steering turns less than half as tightly as full
    lock. ``steering_curve`` samples the response so strategy can invert it.
    """

    forward_gain: Ratio  # 1 at nominal full throttle on good traction: the gauge of an action-second
    reverse_gain: Ratio
    yaw_rate_left: RadiansPerActionSecond
    yaw_rate_right: RadiansPerActionSecond
    trim: Normalized
    lag: ActionSeconds
    slip_health: Probability
    turn_radius: ActionSeconds  # the inverse of the larger yaw rate; the body cannot turn in place
    # Signed yaw rate, counterclockwise positive, at steering values evenly spaced from -1 to +1.
    # Empty means linear between the full-lock rates.
    steering_curve: tuple[RadiansPerActionSecond, ...] = ()


@dataclass(frozen=True)
class ContactEvent:
    """A possible touch, stall or wedge.

    Recovery reacts to a suspected event at once. Only a confirmed event, one an
    independent channel corroborated, becomes map evidence.
    """

    event_id: str
    tick: Ticks
    status: ContactStatus
    kind: ContactKind
    bearing: Radians | None  # None when the evidence does not determine it
    severity: Ratio | None  # closing speed relative to full throttle, when observable
    confidence: Probability
    attributed_to: str | None  # the portal, frontier or place being attempted
    probe: bool  # a deliberate contact probe rather than an accident
    duration: Ticks


@dataclass(frozen=True)
class OriginFix:
    """The body's pose relative to place 0, from the graph or registered against its stored rays."""

    x: ActionSeconds
    z: ActionSeconds
    heading: Radians
    covariance: PoseCovariance
    source: Literal["graph", "ray_registration"]
    age: Ticks
    valid: bool


@dataclass(frozen=True)
class Progress:
    """Displacement achieved against displacement commanded over a recent window."""

    window: Ticks
    commanded: ActionSeconds
    achieved: ActionSeconds
    stuck_suspected: bool


@dataclass(frozen=True)
class RiskBudget:
    """The onboard contact-rate account. Probes and accidents count, suspected or confirmed."""

    contact_rate: PerActionSecond
    probe_rate: PerActionSecond
    accident_rate: PerActionSecond
    rate_budget: PerActionSecond
    eps_explore: Probability  # the per-decision contact budget while exploring
    probe_allowance: Ratio  # the share of the budget probes may spend


@dataclass(frozen=True)
class EpistemicNeed:
    """A request for motion that would make something observable. Never a motor command."""

    axis: NeedAxis
    excitation: Excitation
    bearing: Radians  # where it applies, for parallax and contact probes
    value: Nats
    urgency: Urgency
    expires_at: Ticks
    max_closing_speed: Normalized  # a contact probe stays at or below the probe speed cap


@dataclass(frozen=True)
class EpistemicFlags:
    cold_optics: bool = True  # the optics still carry the wide prior's uncertainty
    unexcited_axes: tuple[CalibrationAxis, ...] = ()  # axes the motion so far has not made observable
    aperture_limited: bool = False  # no usable image gradient in view: vision carries no motion information


@dataclass(frozen=True)
class SpatialContract:
    """Everything strategy reads, published once per tick.

    Each default is a part's unknown value, which it keeps until its producer
    publishes: an empty graph and envelope, cold optics, and None for
    kinematics, progress, risk and the origin fix. A plugin reads a valid
    contract from the first tick.
    """

    frame_index: Ticks
    timestamp_ms: Milliseconds
    graph: PlaceGraph = PlaceGraph()
    envelope: ClearanceEnvelope = ClearanceEnvelope()
    kinematics: Kinematics | None = None
    flags: EpistemicFlags = EpistemicFlags()
    needs: tuple[EpistemicNeed, ...] = ()
    contact_events: tuple[ContactEvent, ...] = ()
    progress: Progress | None = None
    risk: RiskBudget | None = None
    origin_fix: OriginFix | None = None
    # Body frame of the clearance envelope (the graph pose). Dock driving reads it; home steering does not.
    envelope_pose: OriginFix | None = None
