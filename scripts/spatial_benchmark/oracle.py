"""Understanding providers that read the simulator instead of the camera.

Each implements a provider protocol from
``implementations.decision_cycle.memory.shared.spatial_understanding.providers``
and reads the trial's ``Trajectory``: the true pose, the true scene, and the
commands in force. They behave like perfect estimators, not omniscient ones.
SLAM maps only what the camera has had in view, so the strategy still has to
discover the space. Calibration, contacts and the clearance scale are exact.
"""

from __future__ import annotations

import math
from collections import deque
from dataclasses import dataclass, field

import numpy as np

from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ContactEvent,
    Kinematics,
    OriginFix,
    Progress,
    RiskBudget,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import BeliefRaster, FloorGrid, FREE, UNKNOWN
from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.pipeline import (
    MapPipeline,
    MapPose,
    MapState,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)
from scripts.spatial_benchmark import geometry as g
from scripts.spatial_benchmark.oracle_perception import oracle_optics
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import (
    Trajectory,
    TruthFrame,
    contact_bearing_and_severity,
    wrap,
)

CAPTURE_RADIUS = 1.0  # action-seconds around place 0 where the origin fix is a registration
STEERING_SAMPLES = 101
MAP_WINDOW = 16.0  # metres of SLAM storage, independent of the simulator's bounds
PROGRESS_WINDOW = 25  # ticks
STUCK_COMMANDED = 0.5  # action-seconds commanded over the window before progress is judged
STUCK_RATIO = 0.15  # net displacement below this share of the commanded travel suggests being stuck



@dataclass(frozen=True)
class SlamState:
    """Keep the camera's footprint cursor separate from the estimator's map state."""

    mapping: MapState
    next_footprint_frame: int


def _map_pose(pose: SimPose) -> MapPose:
    return MapPose(pose.x, pose.z, pose.heading)


class OracleSlam:
    """Feed visible truth cells, certified footprints and the exact pose to the mapper."""

    def __init__(self, trajectory: Trajectory) -> None:
        scene = trajectory.scene
        self.trajectory = trajectory
        self.grid = FloorGrid(MAP_WINDOW, MAP_WINDOW)
        self.camera = g.OracleCamera.from_scene(scene, self.grid)
        self.mapping = MapPipeline(
            self.grid, _map_pose(trajectory.origin),
            view=g.camera_view(scene, g.VIEW_RANGE * scene.full_speed),
            full_speed=scene.full_speed, radius=scene.radius, turn_radius=scene.turn_radius,
            frontier_match=0.4, facing_radius=0.5, seed_margin=0.2,
        )

    def update(
        self, state: SlamState | None, inputs: UnderstandingInputs, *, calibration, contacts, clearance,
    ) -> tuple[SlamState, SlamEstimate]:
        frames = self.trajectory.frames
        pose = self.trajectory.latest.pose
        cursor = 0 if state is None else state.next_footprint_frame
        footprint = self.mapping.certified_footprint(_map_pose(frame.pose) for frame in frames[cursor:] if not frame.contact)
        floor, walls = self.camera.observe(pose, self.mapping.view.far)
        mapped, estimate = self.mapping.update(
            None if state is None else state.mapping, _map_pose(pose), inputs,
            free=floor, occupied=walls, footprint_clear=footprint,
        )
        x, z, heading = self.trajectory.relative(pose)
        fix = OriginFix(
            x, z, heading, (0.0,) * 9,
            source="ray_registration" if math.hypot(x, z) <= CAPTURE_RADIUS else "graph", age=0, valid=True,
        )
        return SlamState(mapped, len(frames)), SlamEstimate(
            graph=estimate.graph, envelope=estimate.envelope, origin_fix=fix, needs=estimate.needs, aperture_limited=False,
        )


    def belief_raster(self, state: SlamState) -> BeliefRaster:
        """Express the truth camera's observed cells in the same frame as its graph."""
        return self._local_raster(state.mapping.observed, state.mapping.footprint_clear)

    def _local_raster(self, observed_world: np.ndarray, footprint: np.ndarray) -> BeliefRaster:
        speed, origin = self.trajectory.scene.full_speed, self.mapping.origin
        grid = FloorGrid(self.grid.columns / speed, self.grid.rows / speed, self.grid.resolution / speed)
        x, z = grid.centres()
        cos, sin = math.cos(origin.heading), math.sin(origin.heading)
        i, j, inside = self.grid.cells(origin.x + speed * (x * cos + z * sin),
                                       origin.z + speed * (x * sin - z * cos))
        observed = observed_world[i, j].copy()
        observed[(observed == UNKNOWN) & footprint[i, j]] = FREE
        observed[~inside] = UNKNOWN
        return BeliefRaster(grid, observed)


class OracleCalibration:
    """The true kinematics and optics, known from the first tick."""

    def __init__(self, trajectory: Trajectory) -> None:
        scene = trajectory.scene
        turn_radius = scene.action_seconds(scene.turn_radius)
        lag = 1.0 / scene.fps  # a command takes effect at the next frame boundary
        self.calibration = Calibration(
            optics=oracle_optics(scene),
            camera_height_tau=scene.action_seconds(scene.camera_height),
            kinematics=Kinematics(
                1.0, 1.0, scene.curvature(-1.0), -scene.curvature(1.0), 0.0, lag, 1.0, turn_radius,
                steering_curve=tuple(scene.curvature(float(s)) for s in np.linspace(-1.0, 1.0, STEERING_SAMPLES)),
            ),
            cold_optics=False, unexcited_axes=(), needs=(),
        )

    def update(self, state, inputs: UnderstandingInputs, *, contacts):
        return state, self.calibration


@dataclass
class ContactState:
    next_frame: int = 1
    events: int = 0
    contacts: int = 0
    probes: int = 0
    travelled: float = 0.0  # action-seconds
    window: deque = field(default_factory=lambda: deque(maxlen=PROGRESS_WINDOW))  # (commanded, pose before)


class OracleContacts:
    """Every contact the simulator registers, confirmed at once with its true bearing and severity."""

    def __init__(self, trajectory: Trajectory) -> None:
        self.trajectory = trajectory

    def update(self, state, inputs: UnderstandingInputs, *, calibration, slam):
        scene, frames = self.trajectory.scene, self.trajectory.frames
        state = state or ContactState()
        fresh = frames[state.next_frame:]
        commanded = sum(abs(frame.throttle) for frame in fresh) / scene.fps
        state.travelled += sum(scene.action_seconds(math.hypot(b.pose.x - a.pose.x, b.pose.z - a.pose.z))
                               for a, b in zip(frames[state.next_frame - 1:], fresh, strict=False))
        state.window.append((commanded, frames[state.next_frame - 1].pose))
        events = []
        for index, frame in enumerate(fresh, start=state.next_frame):
            if frame.contact and not frames[index - 1].contact:
                state.events += 1
                state.contacts += 1
                event = self._event(state.events, frame, inputs)
                events.append(event)
                state.probes += int(event.probe)
        state.next_frame = len(frames)
        window_commanded = sum(item[0] for item in state.window)
        start = state.window[0][1]
        end = frames[-1].pose
        achieved = scene.action_seconds(math.hypot(end.x - start.x, end.z - start.z))
        # A multi-point turn can change heading while hardly moving the centre.
        yaw = scene.action_seconds(scene.turn_radius) * abs(wrap(end.heading - start.heading))
        progress = Progress(PROGRESS_WINDOW, window_commanded, achieved,
                            stuck_suspected=window_commanded >= STUCK_COMMANDED
                            and max(achieved, yaw) < STUCK_RATIO * window_commanded)
        exposure = max(state.travelled, 1e-6)
        risk = RiskBudget(state.contacts / exposure, state.probes / exposure,
                          (state.contacts - state.probes) / exposure, rate_budget=0.02, eps_explore=0.02,
                          probe_allowance=0.25)
        return state, Contacts(tuple(events), progress, risk, freeze_until=inputs.frame_index)

    def _event(self, number: int, frame: TruthFrame, inputs: UnderstandingInputs) -> ContactEvent:
        bearing, severity = contact_bearing_and_severity(self.trajectory.scene, frame)
        need = None if inputs.mission is None else inputs.mission.serving
        probe = need is not None and abs(frame.throttle) <= need.max_closing_speed
        return ContactEvent(
            f"contact-{number}", inputs.frame_index, "confirmed", "probe_contact" if probe else "bump",
            bearing, severity, 1.0, None if inputs.mission is None else inputs.mission.target, probe=probe, duration=1,
        )


class OracleClearanceScale:
    """The oracle's sigma is already exact, so the conformal quantile stays at one."""

    def update(self, state, inputs: UnderstandingInputs, *, slam, contacts):
        return state, ClearanceScale(quantile=1.0, miscoverage=0.05)
