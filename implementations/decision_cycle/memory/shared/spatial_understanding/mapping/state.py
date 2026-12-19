"""The mapper's pose, estimate and history: the values every mapping module shares."""

from __future__ import annotations

import math
from dataclasses import dataclass, field, fields, replace

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    EpistemicNeed,
    FrontierClosure,
    PlaceGraph,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.shared.units import PoseCovariance

NATS_PER_CELL = math.log(2.0)  # an unseen cell is an even bet between free and occupied


@dataclass(frozen=True)
class MapPose:
    """A pose in the grid frame. Positive heading turns from +x toward +z.

    The grid uses x forward and z right at heading zero. Pose covariance, when
    supplied, is already in the published place-0 frame and units.
    """

    x: float
    z: float
    heading: float
    covariance: PoseCovariance = (0.0,) * 9

    def relative_to(self, origin: MapPose, full_speed: float) -> tuple[float, float, float]:
        """Express this grid pose in the contract's counterclockwise action-time frame."""
        dx, dz = self.x - origin.x, self.z - origin.z
        forward = dx * math.cos(origin.heading) + dz * math.sin(origin.heading)
        left = dx * math.sin(origin.heading) - dz * math.cos(origin.heading)
        return forward / full_speed, left / full_speed, wrap(origin.heading - self.heading)


@dataclass(frozen=True)
class MapEstimate:
    """The contract geometry that can be derived independently of pose registration."""

    graph: PlaceGraph
    envelope: ClearanceEnvelope
    needs: tuple[EpistemicNeed, ...]


def wrap(angle: float) -> float:
    return math.remainder(angle, math.tau)


@dataclass(frozen=True, kw_only=True)
class MapHistory:
    """Retain frontier identities and approach outcomes independently of any raster."""
    places: dict[str, MapPose] = field(default_factory=dict)
    surveys: dict[str, tuple[float, ...]] = field(default_factory=dict)
    portals: dict[tuple[str, str], int] = field(default_factory=dict)  # traversals
    current: str = "place-0"
    closures: int = 0
    frontiers: list[tuple[str, float, float]] = field(default_factory=list)  # id, world target
    next_frontier: int = 1
    failed: dict[str, int] = field(default_factory=dict)
    views: dict[str, tuple[float, float, float]] = field(default_factory=dict)  # each frontier's viewpoint: x, z, facing
    failed_views: dict[str, tuple[tuple[float, float, float], ...]] = field(default_factory=dict)  # tried and failed
    blacklist: dict[str, int] = field(default_factory=dict)
    handled_episodes: set[str] = field(default_factory=set)
    last_abandonment: int = -1
    view_cache: tuple[g.GridView, np.ndarray, dict[tuple[tuple[int, int], float], tuple[np.ndarray, ...]]] | None = None
    # Unknown lip cells (flat indices) and last published status, so a later tick can
    # tell an observed edge from a lost identity. Neither value is read by strategy.
    frontier_lips: dict[str, tuple[int, ...]] = field(default_factory=dict)
    # Unknown cells behind each lip when it was recorded (flat indices): the observation witness.
    frontier_witness: dict[str, tuple[int, ...]] = field(default_factory=dict)
    frontier_status: dict[str, str] = field(default_factory=dict)
    frontier_unbanned: dict[str, int] = field(default_factory=dict)
    last_frontier_closures: tuple[FrontierClosure, ...] = ()
    # Gain-only. Per cell, how many fused scans traced it within gain range, unoccluded, and left it unknown
    # with no floor, wall or moat evidence. Frontier view gain skips cells at EMPTY_LOOK_LIMIT; nothing else reads it.
    empty_looks: np.ndarray | None = None
    last_look: int = -1  # newest scan tick already counted into empty_looks


@dataclass(frozen=True, eq=False)
class MapState(MapHistory):
    """Bundle accumulated masks with their mapper history for an incremental caller."""

    observed: np.ndarray
    footprint_clear: np.ndarray
    view_rays: dict[tuple[tuple[int, int], float], tuple[np.ndarray, ...]] = field(default_factory=dict)
    # What stops a hypothetical gain ray: occupied cells and observed wall faces. None means occupied cells only.
    gain_occluders: np.ndarray | None = None
    # Unknown cells whose centre a fused scan imaged as floor. Gain counting skips them; nothing else reads them.
    gain_seen: np.ndarray | None = None

    def occluders(self) -> np.ndarray:
        """Cells that stop a hypothetical view-gain ray. Navigation never reads them."""
        return self.observed == g.OCCUPIED if self.gain_occluders is None else self.gain_occluders

    def history(self) -> MapHistory:
        """Discard raster and sight caches once a raw-ray caller has used the result."""
        return MapHistory(**{item.name: getattr(self, item.name) for item in fields(MapHistory)})

    def working_copy(self) -> MapState:
        """Keep changes local until the mapper has produced the next estimate."""
        return replace(
            self, observed=self.observed.copy(), footprint_clear=self.footprint_clear.copy(),
            places=self.places.copy(), surveys=self.surveys.copy(), portals=self.portals.copy(),
            failed=self.failed.copy(), views=self.views.copy(), failed_views=self.failed_views.copy(),
            blacklist=self.blacklist.copy(),
            handled_episodes=self.handled_episodes.copy(), view_rays=self.view_rays.copy(),
            frontier_lips=self.frontier_lips.copy(), frontier_witness=self.frontier_witness.copy(),
            frontier_status=self.frontier_status.copy(),
            frontier_unbanned=self.frontier_unbanned.copy(),
        )
