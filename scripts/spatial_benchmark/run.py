"""Run benchmark trials: the decision cycle in lockstep with the native simulator.

Each decision writes the host's inputs, runs the cycle, applies the action's
control from the next frame boundary, and steps the simulator five frames.
The understanding hosts carry the oracle providers; strategy is the
production plugins. A trial ends on a confirmed stop, a stuck report, the
suite's stall rule, or its decision budget.
"""

from __future__ import annotations

import json
import random
from collections import deque
from dataclasses import asdict, dataclass
from math import radians
from pathlib import Path
from typing import Any

import numpy as np

from autonomy.decision_cycle.action.publication import write_host_inputs
from autonomy.decision_cycle.action.runner import ActionRunner
from autonomy.decision_cycle.action.selected import SelectedAction
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle, DecisionCycleResult, DecisionSteps
from autonomy.decision_cycle.memory.runner import MemoryRunner
from autonomy.decision_cycle.observation.perception_summary import PerceptionSummary
from autonomy.decision_cycle.observation.runner import ObservationRunner
from autonomy.decision_cycle.perception.runner import PerceptionRunner
from autonomy.decision_cycle.plan.runner import PlanRunner
from autonomy.decision_cycle.proposal.runner import ProposalRunner
from autonomy.decision_cycle.timing import step_timing
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from autonomy.vehicle import FRONT_CAMERA_SENSOR_ID, SensorFrame, SensorReading
from implementations.decision_cycle.memory.plugins.clearance_conformal.plugin import ClearanceConformal
from implementations.decision_cycle.memory.plugins.contact_monitor.plugin import ContactMonitor
from implementations.decision_cycle.memory.plugins.embodiment_calibration.plugin import EmbodimentCalibration
from implementations.decision_cycle.memory.plugins.seam_contract.plugin import SeamContract
from implementations.decision_cycle.memory.plugins.topometric_slam.plugin import TopometricSlam
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_understanding.hosting import HostedState
from implementations.decision_cycle.memory.shared.spatial_understanding.providers import SlamProvider
from implementations.decision_cycle.perception.plugins.d1_column_prior.plugin import D1ColumnPrior
from implementations.decision_cycle.perception.plugins.d1_feature_tracks.plugin import D1FeatureTracks
from implementations.decision_cycle.plan.plugins.risk_filter.plugin import RiskFilter
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.proposal.plugins.frontier_explorer.plugin import FrontierExplorer
from implementations.decision_cycle.proposal.plugins.homing.plugin import Homing
from implementations.decision_cycle.proposal.plugins.mission_fsm.plugin import MissionFsm
from implementations.decision_cycle.proposal.plugins.recovery.plugin import Recovery
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from scripts.spatial_benchmark.evaluation import (
    CRITERIA, DecisionSample, Layout, legacy_grade, spec_grade, stationary_decision,
)
from scripts.spatial_benchmark.oracle import OracleCalibration, OracleClearanceScale, OracleContacts, OracleSlam, SlamState
from scripts.spatial_benchmark.oracle_perception import OracleColumnPrior, OracleFeatureTracks
from scripts.spatial_benchmark.render import render
from scripts.spatial_benchmark.simulator import SIMULATOR_DIR, LockstepSimulator
from scripts.spatial_benchmark.truth import Scene, Trajectory

MAPS_DIR = SIMULATOR_DIR / "maps"
SUITES = {
    "eval_suite_v1": Path(__file__).resolve().parents[1] / "agent_driving" / "eval_suite_v1.json",
    "objects": Path(__file__).resolve().parent / "suites" / "objects.json",
}
CLOCK_START_MS = 1_000_000
FRAMES_PER_DECISION = 5
APPLICATION_WINDOW = 32


@dataclass(frozen=True)
class Trial:
    trial_id: str
    map_name: str
    seed: int | None
    budget: int
    stall_no_new_room: int | None


def load_suite(name: str) -> list[Trial]:
    record = json.loads(SUITES[name].read_text(encoding="utf-8"))
    return [Trial(item["id"], item["map"], item.get("seed"), int(item["budget_decisions"]),
                  item.get("stall_no_new_room")) for item in record["trials"]]


def seeded_spawn(spawn: dict[str, float], seed: int) -> dict[str, float]:
    """eval_suite_v1's start perturbation, drawn exactly as when the suite was built."""
    rng = random.Random(seed)
    return {"x": spawn["x"] + rng.uniform(-0.3, 0.3), "z": spawn["z"] + rng.uniform(-0.2, 0.2),
            "headingRadians": spawn["headingRadians"] + radians(rng.uniform(-25.0, 25.0))}


def build_cycle(trajectory: Trajectory, *, slam: SlamProvider | None = None) -> DecisionCycle:
    """Production hosts carrying oracle providers, then the production strategy."""
    return DecisionCycle(DecisionSteps(
        perception=PerceptionRunner.from_plugins({
            "d1_column_prior": D1ColumnPrior(provider=OracleColumnPrior(trajectory)),
            "d1_feature_tracks": D1FeatureTracks(provider=OracleFeatureTracks(trajectory)),
        }),
        observation=ObservationRunner.from_plugins({"perception_summary": PerceptionSummary()}),
        memory=MemoryRunner.from_plugins({
            "contact_monitor": ContactMonitor(provider=OracleContacts(trajectory)),
            "embodiment_calibration": EmbodimentCalibration(provider=OracleCalibration(trajectory)),
            "topometric_slam": TopometricSlam(provider=slam if slam is not None else OracleSlam(trajectory)),
            "clearance_conformal": ClearanceConformal(provider=OracleClearanceScale()),
            "seam_contract": SeamContract(),
        }),
        proposal=ProposalRunner.from_plugins({
            "mission_fsm": MissionFsm(), "frontier_explorer": FrontierExplorer(), "homing": Homing(),
            "recovery": Recovery(),
        }),
        plan=PlanRunner.from_plugins({"risk_filter": RiskFilter()}),
        action=ActionRunner.from_plugins({"selected": SelectedAction()}),
    ))


class PluginError(RuntimeError):
    """A plugin raised. The steps isolate plugin errors; a benchmark must not."""


def require_no_plugin_error(cycle: DecisionCycle, result: DecisionCycleResult) -> None:
    """Fail the trial with the recorded error from the original invocation."""
    steps = cycle.steps
    for name in ("perception", "observation", "memory", "plan", "action"):
        runner = getattr(steps, name)
        if runner is not None and runner.last_error:
            raise PluginError(f"{name}: {runner.last_error}")
    if result.perception is not None:
        for run in result.perception.plugin_runs:
            if run.status in ("error", "unavailable"):
                raise PluginError(f"perception/{run.plugin_id}: {run.error}")
    proposal = result.proposal
    if proposal is None:
        return
    if proposal.status == "error":
        raise PluginError(f"proposal: {proposal.reason}")
    timing = step_timing(result.timing, "proposal")
    errors = {} if timing is None else {record["plugin_id"]: record["error"] for record in timing["plugins"]}
    for candidate in proposal.candidates:
        if candidate.lifecycle == "error":
            detail = errors.get(candidate.plugin_id) or candidate.reason
            raise PluginError(f"proposal/{candidate.plugin_id}: {detail}")


def _load_trial(trial: Trial) -> tuple[dict[str, Any], Layout | None]:
    """Resolve the suite's spawn and validate it before starting any decisions."""
    document = json.loads((MAPS_DIR / f"{trial.map_name}.json").read_text(encoding="utf-8"))
    sidecar = MAPS_DIR / f"{trial.map_name}.areas.json"
    layout = Layout.load(sidecar) if sidecar.is_file() else None
    if trial.seed is not None:
        document["spawn"] = seeded_spawn(document["spawn"], trial.seed)
    spawn = (document["spawn"]["x"], document["spawn"]["z"])
    if layout is not None and layout.area_at(spawn) != layout.start_area:
        raise ValueError(f"seed {trial.seed} of {trial.map_name} did not spawn in {layout.start_area}")
    return document, layout


def decision_sensor_frame(frame_id: str, stamp: int) -> SensorFrame:
    """Supply the feed envelope when perception gets its geometry from truth."""
    camera = SensorReading(
        FRONT_CAMERA_SENSOR_ID, "camera", stamp, value=np.zeros((3, 4, 3), np.uint8),
        metadata={"decision": frame_id},
    )
    return SensorFrame(frame_id, {FRONT_CAMERA_SENSOR_ID: camera}, stamp, stamp, metadata={"decision": frame_id})


def run_trial(trial: Trial, sim: LockstepSimulator, out_dir: Path, *, render_every: int | None = None) -> dict[str, Any]:
    document, layout = _load_trial(trial)
    scene = Scene.from_map(document)
    trajectory = Trajectory(scene, sim.load(document))
    slam = OracleSlam(trajectory)
    cycle = build_cycle(trajectory, slam=slam)
    shared: dict[str, object] = {}
    applications: deque[ControlApplication] = deque(maxlen=APPLICATION_WINDOW)
    samples = [DecisionSample(0, 0, trajectory.origin, 0.0, 0.0, None, None, None, False)]
    rooms: set[str] = set()
    last_new_room, stopped, termination = 0, 0, "budget"
    perception_ms = 0.0
    out_dir.mkdir(parents=True, exist_ok=True)
    with (out_dir / "trace.jsonl").open("w", encoding="utf-8") as trace:
        for decision in range(1, trial.budget + 1):
            stamp = CLOCK_START_MS + round(1000 * sim.frame / scene.fps)
            write_host_inputs(shared, mode="autonomy", user_steering=None, user_throttle=None,
                              control_applications=tuple(applications))
            frame_id = f"decision-{decision}"
            context = DecisionFrameContext(
                frame_id=frame_id, frame_index=decision, timestamp_ms=stamp, shared_memory=shared,
                sensor_frame=decision_sensor_frame(frame_id, stamp),
            )
            result = cycle.run(context)
            require_no_plugin_error(cycle, result)
            perception_ms += step_timing(result.timing, "perception")["duration_ms"]
            control = result.action.control if result.action and result.action.control else AutonomyControl()
            sim.apply(control.throttle, control.steering)
            applications.append(ControlApplication(context.frame_id, "autonomy", True, "applied", control,
                                                   delivered_at_ms=stamp + round(1000 / scene.fps)))
            contact = False
            for _ in range(FRAMES_PER_DECISION):
                contact |= trajectory.record(sim.step(), control.throttle, control.steering).contact
            sample = _sample(decision, sim.frame, trajectory, control, shared, contact)
            samples.append(sample)
            line = _trace_line(sample, shared)
            line["plan_reason"] = None if result.plan is None else result.plan.reason
            trace.write(json.dumps(line) + "\n")
            if render_every is not None and decision % render_every == 0:
                _render(out_dir / f"decision-{decision:05d}.png", slam, shared, samples)
            if sample.phase == "stuck_reported":
                termination = "stuck_reported"
                break
            stopped = (stopped + 1 if sample.phase == "stop"
                       and stationary_decision(trajectory, samples[-2].frame, sample) else 0)
            if stopped >= CRITERIA.stop_decisions:
                termination = "stopped"
                break
            if layout is not None and trial.stall_no_new_room is not None:
                area = layout.area_at((sample.pose.x, sample.pose.z))
                if area not in (None, layout.start_area) and area not in rooms:
                    rooms.add(area)
                    last_new_room = decision
                if decision - last_new_room >= trial.stall_no_new_room and len(rooms) < len(layout.areas) - 1:
                    termination = "stalled"
                    break
    if render_every is not None:
        _render(out_dir / "final.png", slam, shared, samples)
    contract = SEAM.read(shared)
    open_frontiers = 0 if contract is None else sum(1 for item in contract.graph.frontiers if item.status == "open")
    summary = {
        "trial": trial.trial_id, "map": trial.map_name, "seed": trial.seed, "termination": termination,
        "spec": spec_grade(trajectory, samples, open_frontiers=open_frontiers, budget=trial.budget),
        "legacy": None if layout is None else legacy_grade(layout, samples, trajectory, budget=trial.budget),
        "trial_definition": asdict(trial),
        "perception_seconds": round(perception_ms / 1000, 6),
    }
    (out_dir / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def _render(path: Path, slam: OracleSlam, shared: dict[str, object], samples: list[DecisionSample]) -> None:
    contract = SEAM.read(shared)
    held = shared.get("memory.topometric_slam.state")
    if contract is not None and isinstance(held, HostedState) and isinstance(held.provider_state, SlamState):
        render(path, grid=slam.grid, observed=held.provider_state.mapping.observed, obstacles=slam.camera.occluders,
               trajectory=slam.trajectory, samples=samples, graph=contract.graph)


def _sample(decision: int, frame: int, trajectory: Trajectory, control: AutonomyControl,
            shared: dict[str, object], contact: bool) -> DecisionSample:
    mission, verdict = MISSION.read(shared), FILTER.read(shared)
    return DecisionSample(
        decision, frame, trajectory.latest.pose, control.throttle, control.steering,
        None if mission is None else mission.phase, None if mission is None else mission.target,
        None if verdict is None else verdict.status, contact,
    )


def _trace_line(sample: DecisionSample, shared: dict[str, object]) -> dict[str, Any]:
    contract = SEAM.read(shared)
    mission = MISSION.read(shared)
    graph = None if contract is None else contract.graph
    frontier = None if graph is None or sample.target is None else next(
        (item for item in graph.frontiers if item.frontier_id == sample.target), None,
    )
    return {
        "decision": sample.decision, "frame": sample.frame,
        "pose": {"x": round(sample.pose.x, 4), "z": round(sample.pose.z, 4), "heading": round(sample.pose.heading, 4)},
        "throttle": round(sample.throttle, 3), "steering": round(sample.steering, 3), "phase": sample.phase,
        "target": sample.target, "verdict": sample.verdict, "contact": sample.contact,
        "abandoned": None if mission is None else mission.abandoned,
        "target_view": None if frontier is None else {
            "x": round(frontier.x, 4), "z": round(frontier.z, 4), "facing": round(frontier.facing, 4),
            "anchor": frontier.anchor, "gain": round(frontier.expected_gain, 2), "reach": round(frontier.reach_cost, 4),
            "failed_attempts": frontier.failed_attempts,
        },
        "places": 0 if graph is None else len(graph.places),
        "frontiers_open": 0 if graph is None else sum(1 for item in graph.frontiers if item.status == "open"),
        "frontiers_unresolved": [] if graph is None else [
            item.frontier_id for item in graph.frontiers if item.status == "unresolved"
        ],
        "sweep_bearing": None if mission is None or mission.serving is None else mission.serving.bearing,
    }
