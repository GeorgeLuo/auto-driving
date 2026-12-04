"""Record a policy's bottlenecks on its own trajectory, through any SLAM provider."""

from __future__ import annotations

import json
import math
from collections import Counter
from dataclasses import asdict, replace
from typing import TextIO

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping import grid as g
from implementations.decision_cycle.plan.plugins.risk_filter.plugin import RiskFilter
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.arcs import crosses_zero_parallax, steering_curvature
from scripts.spatial_benchmark import geometry
from scripts.spatial_benchmark.handicapped import HandicappedOracleSlam, HandicappedState
from scripts.spatial_benchmark.oracle import SlamState
from scripts.spatial_benchmark.replay import doorway_points
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.streaks import _convention_a_overshoots
from scripts.spatial_benchmark.truth import relative_pose


class EvidenceRecorder:
    """Wrap the driving provider and observe its published seam after strategy runs."""

    def __init__(self, slam, trajectory, layout, trace: TextIO):
        self.slam = slam
        self.trajectory = trajectory
        self.trace = trace
        scene = trajectory.scene
        self.camera = geometry.OracleCamera.from_scene(scene, geometry.floor_grid(scene))
        self.reachable = geometry.reachable_floor(scene, self.camera.grid, trajectory.origin)
        self.coverage = np.zeros(self.camera.grid.shape, bool)
        self.doors = doorway_points(layout, self.camera.grid, self.reachable, self.camera.grid.resolution / 2)
        self.first_seen = {}
        self.first_standable = {}
        self.counts = Counter()
        self.safety = Counter()
        self.dock_headings = []
        self.previous_grid = None
        self.world_solid = None
        self.filter = RiskFilter()
        self.dock_radius = MissionConfig().dock_radius

    def update(self, state, inputs, **upstream):
        self.state, estimate = self.slam.update(state, inputs, **upstream)
        return self.state, estimate

    def belief_raster(self, state):
        return self.slam.belief_raster(state)

    def record_decision(self, result):
        tick = result.context.frame_index
        shared = result.context.shared_memory
        contract = SEAM.read(shared)
        if contract is None:
            return
        trajectory = self.trajectory
        pose = trajectory.latest.pose
        truth = trajectory.relative(pose)
        fix = contract.origin_fix
        envelope = contract.envelope
        scene = trajectory.scene
        visible, _ = self.camera.observe(pose, geometry.VIEW_RANGE * scene.full_speed)
        self.coverage |= visible
        coverage = (self.coverage & self.reachable).sum() / max(self.reachable.sum(), 1)
        opened = sum(frontier.status == "open" for frontier in contract.graph.frontiers)
        missed = math.hypot(*truth[:2]) <= self.dock_radius and (fix is None or fix.source != "ray_registration")
        if missed:
            self.dock_headings.append({"decision": tick, "heading": truth[2]})
        capped = self._parallax_cap(result, contract)
        self.counts.update(decisions=1, fully_seen_open=int(coverage == 1 and opened > 0))
        if capped is not None:
            self.counts.update([capped])
        belief = self.belief_raster(self.state)
        self._record_doors(belief, tick)
        safety, overshoots = _convention_a_overshoots(envelope, trajectory)
        if isinstance(self.state, (HandicappedState, SlamState)):
            safety.update(self._oracle_floor_leaks(envelope))
        self.safety.update(safety)
        self.trace.write(json.dumps({
            "decision": tick, "true_pose": truth, "origin_fix": None if fix is None else asdict(fix),
            "grid": asdict(belief.grid) if self.previous_grid is None else None,
            "grid_diffs": self._grid_diffs(belief.observed),
            "open_frontiers": opened, "seen_coverage": float(coverage), "zero_parallax_cap": capped,
            "frontiers": [{**asdict(frontier),
                           "reach_cost": frontier.reach_cost if math.isfinite(frontier.reach_cost) else None}
                          for frontier in contract.graph.frontiers],
            "envelope": asdict(envelope), "safety": safety, "polar_overshoots": overshoots,
            "phase": None if (mission := MISSION.read(shared)) is None else mission.phase,
            "control": asdict(result.control), "cycle_ms": result.duration_ms,
        }, allow_nan=False) + "\n")

    def _parallax_cap(self, result, contract):
        envelope = contract.envelope
        mission = MISSION.read(result.context.shared_memory)
        if not any(envelope.zero_parallax) or mission is None or result.plan is None or contract.kinematics is None:
            return None
        active = next((candidate for candidate in result.plan.candidates
                       if candidate.plugin_id == mission.active_plugin
                       and candidate.is_active(result.context.frame_id)), None)
        if active is None or active.command is None:
            return None
        clean = replace(contract, envelope=replace(envelope, zero_parallax=(False,) * len(envelope.bearings)))
        uncapped = self.filter.govern(active.command, clean, mission)
        actual = result.control.throttle
        if abs(uncapped.throttle) <= abs(actual) + 1e-9:
            return None
        if not isinstance(self.slam, HandicappedOracleSlam):
            return "capped_scope_unknown"
        curvature = steering_curvature(active.command.steering, contract.kinematics)
        stopping = abs(active.command.throttle) * (self.filter.horizon_s + contract.kinematics.lag)
        distance = min(stopping, stopping + uncapped.barrier)
        inspected = replace(envelope, zero_parallax=self.slam.braking_bits(self.state, envelope, distance))
        inside = crosses_zero_parallax(inspected, curvature, 1 if active.command.throttle > 0 else -1, distance)
        return "capped_inside_braking" if inside else "capped_outside_braking"

    def _record_doors(self, belief, tick):
        if not self.doors:
            return
        grid = belief.grid
        scene, origin = self.trajectory.scene, self.trajectory.origin
        blocked = g.within_radius((belief.observed == g.OCCUPIED) | (belief.observed == g.PRIOR),
                                  math.sqrt(2) * scene.action_seconds(scene.radius) + grid.resolution * math.sqrt(0.5),
                                  grid.resolution)
        unknown = g.within_radius(belief.observed == g.UNKNOWN, scene.action_seconds(scene.radius), grid.resolution)
        for name, points in self.doors.items():
            i, j, inside = self.camera.grid.cells(*points.T)
            if (inside & self.coverage[i, j]).any():
                self.first_seen.setdefault(name, tick)
            local = [relative_pose(origin, SimPose(0, x, z, 0), scene.full_speed)[:2] for x, z in points]
            i, j, inside = grid.cells(*np.asarray(local).reshape(-1, 2).T)
            if name in self.first_seen and (inside & ~(blocked | unknown)[i, j]).any():
                self.first_standable.setdefault(name, tick)

    def _grid_diffs(self, observed):
        previous = np.full(observed.shape, g.UNKNOWN, np.int8) if self.previous_grid is None else self.previous_grid
        changed = np.flatnonzero(observed != previous)
        self.previous_grid = observed
        return np.column_stack((changed, observed.ravel()[changed])).tolist()

    def _oracle_floor_leaks(self, envelope):
        state = self.state
        observed = state.observed if isinstance(state, HandicappedState) else state.mapping.observed
        if self.world_solid is None:
            self.world_solid = geometry.rasterize(self.trajectory.scene, self.slam.grid, colliding_only=False)
        verified = state.verified if isinstance(state, HandicappedState) else observed == g.FREE
        footprint = state.footprint_clear if isinstance(state, HandicappedState) else state.mapping.footprint_clear
        floor = observed == g.FREE
        leak = floor & self.world_solid
        # A raster audit covers the whole stored map. A second audit samples
        # the published polar clearance in the current decision frame.
        pose = self.trajectory.latest.pose
        distances = np.minimum(np.asarray(envelope.tau)[:, None] * self.trajectory.scene.full_speed,
                               np.arange(1, math.ceil(self.slam.mapping.view.far / self.slam.grid.resolution) + 1)
                               * self.slam.grid.resolution)
        angles = pose.heading - np.asarray(envelope.bearings)[:, None]
        i, j, inside = self.slam.grid.cells(pose.x + distances * np.cos(angles), pose.z + distances * np.sin(angles))
        polar = inside & (distances > 0) & leak[i, j]
        return {
            "verified_floor_leaks": int((leak & (verified | footprint)).sum()),
            "prior_floor_leaks": int((leak & ~(verified | footprint)).sum()),
            "polar_verified_floor_leaks": int((polar & (verified | footprint)[i, j]).sum()),
            "polar_prior_floor_leaks": int((polar & ~(verified | footprint)[i, j]).sum()),
        }

    def summary(self):
        count = max(1, self.counts["decisions"])
        caps = {key: self.counts[key] for key in ("capped_inside_braking", "capped_outside_braking", "capped_scope_unknown")}
        return {
            "counts": dict(self.counts),
            "zero_parallax_cap_share": sum(caps.values()) / count,
            "zero_parallax_caps": caps,
            "dock_without_registration": self.dock_headings,
            "safety": dict(self.safety),
            "doorways": {name: {"first_seen": self.first_seen.get(name), "first_standable": self.first_standable.get(name)}
                         for name in self.doors},
        }
