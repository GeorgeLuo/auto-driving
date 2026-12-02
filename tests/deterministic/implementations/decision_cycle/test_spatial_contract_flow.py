"""Two decision ticks from a camera frame to a plan, through the spatial contract.

The providers are stubs with fixed answers and the plugins are the thinnest
hosts the harness accepts, named for the plugins the navigation spec
describes. The real step runners check every write against key ownership, so
a passing run shows each value lands in a key its step may write, and that the
one-tick lags between steps line up.
"""

from __future__ import annotations

import unittest
from dataclasses import replace

import numpy as np

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle
from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from autonomy.decision_cycle.memory.runner import MemoryRunner
from autonomy.decision_cycle.observation.publication import read_observation
from autonomy.decision_cycle.perception.evidence.values import PerceptionEvidenceBatch
from autonomy.decision_cycle.perception.plugin import PerceptionPluginContract, PerceptionPluginWarmingUp
from autonomy.decision_cycle.perception.runner import PerceptionRunner
from autonomy.decision_cycle.plan.runner import PlanRunner
from autonomy.decision_cycle.proposal.values import ActionProposal, ProposedVehicleCommand, SourceRef
from autonomy.decision_cycle.steps import decision_steps
from autonomy.vehicle import FRONT_CAMERA_SENSOR_ID, SensorFrame, SensorReading
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope,
    ContactEvent,
    EpistemicFlags,
    EpistemicNeed,
    Frontier,
    Kinematics,
    OriginFix,
    Place,
    PlaceGraph,
    Progress,
    RiskBudget,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import read_understanding_inputs
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import (
    CALIBRATION,
    CLEARANCE_SCALE,
    CONTACTS,
    SLAM,
)
from implementations.decision_cycle.memory.shared.spatial_understanding.seam import compose_spatial_contract
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)
from implementations.decision_cycle.perception.feeds.camera import FRONT_CAMERA_RGB_INPUT, CameraFrame
from implementations.decision_cycle.perception.shared.spatial_understanding.publication import (
    FEATURE_TRACKS,
    boundary_evidence,
    read_boundary_prior,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    ColumnPrior,
    FeatureTrack,
    FeatureTracks,
    Optics,
)
from implementations.decision_cycle.plan.shared.traversal_strategy.publication import FILTER
from implementations.decision_cycle.plan.shared.traversal_strategy.values import FilterOutcome
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission
from tests.support.action_fixtures import FirstActivePlan, proposal_runner

TICK_MS = 100
OPTICS = Optics(focal=320.0, distortion=0.1, pitch=0.18, roll=0.0, covariance=(0.0,) * 16, epoch=1)
KINEMATICS = Kinematics(
    forward_gain=1.0, reverse_gain=0.8, yaw_rate_left=2.0, yaw_rate_right=1.8,
    trim=0.0, lag=0.08, slip_health=1.0, turn_radius=0.5,
)
NEED = EpistemicNeed(
    axis="optical_f", excitation="arc", bearing=0.0, value=0.8, urgency="advisory",
    expires_at=40, max_closing_speed=0.0,
)
ENVELOPE = ClearanceEnvelope(
    bearings=(-0.5, 0.0, 0.5), tau=(0.6, 2.0, 1.2), sigma=(0.1, 0.2, 0.1),
    provenance=("parallax_verified", "prior_only", "parallax_verified"),
    thin_hazard=(False, False, False), zero_parallax=(False, True, False),
)
GRAPH = PlaceGraph(
    places=(Place("place-0", 0.0, 0.0, 0.0, (0.0,) * 9, (0.5,) * 8, is_origin=True),),
    frontiers=(Frontier("frontier-1", "place-0", 1.4, 0.6, 0.4, "occlusion_jump", 1.2, 1.5, 0.3, "open", 0, 0),),
    current_place="place-0", last_safe_place="place-0",
)


class ColumnModel:
    def infer(self, frame, optics):
        column = ColumnPrior(bearing=0.0, elevation=0.3, elevation_sigma=0.02, stop=1.5, jamb=0.1, abstain=False)
        return BoundaryPrior((column,), up=(0.0,), latitude=(0.3,), optics_epoch=0 if optics is None else optics.epoch)


class Tracker:
    """Its state is the previous frame's capture time, so tracks start on the second frame."""

    def update(self, state, frame):
        track = FeatureTrack(previous=(10.0, 20.0), current=(10.5, 21.0), min_eigenvalue=0.4)
        tracks = None if state is None else FeatureTracks(frame.captured_at_ms, state, (track,))
        return frame.captured_at_ms, tracks


class ContactDetector:
    def update(self, state, inputs, *, calibration, slam):
        event = ContactEvent(
            event_id=f"contact-{inputs.frame_index}", tick=inputs.frame_index, status="suspected",
            kind="motion_mismatch", bearing=None, severity=None, confidence=0.4,
            attributed_to=None if inputs.mission is None else inputs.mission.target, probe=False, duration=1,
        )
        progress = Progress(window=30, commanded=0.5, achieved=0.45, stuck_suspected=False)
        risk = RiskBudget(0.0, 0.0, 0.0, rate_budget=0.02, eps_explore=0.02, probe_allowance=0.25)
        return None, Contacts((event,), progress, risk, freeze_until=0)


class Calibrator:
    def update(self, state, inputs, *, contacts):
        return None, Calibration(OPTICS, KINEMATICS, cold_optics=False, unexcited_axes=("optical_f",), needs=(NEED,))


class Slam:
    def update(self, state, inputs, *, calibration, contacts, clearance):
        fix = OriginFix(0.0, 0.0, 0.0, (0.0,) * 9, source="graph", age=0, valid=True)
        return None, SlamEstimate(GRAPH, ENVELOPE, fix, needs=(), aperture_limited=False)


class Conformal:
    def update(self, state, inputs, *, slam, contacts):
        return None, ClearanceScale(quantile=2.0, miscoverage=0.05)


class ColumnPriorPlugin:
    plugin_id = "d1_column_prior"
    contract = PerceptionPluginContract(inputs=(FRONT_CAMERA_RGB_INPUT,))

    def __init__(self, model) -> None:
        self.model = model

    def perceive(self, inputs):
        calibration = CALIBRATION.read(inputs.shared_memory)  # the previous tick's
        optics = None if calibration is None else calibration.optics
        return boundary_evidence(self.model.infer(inputs.require("frame", CameraFrame), optics), self.plugin_id)


class FeatureTrackPlugin:
    plugin_id = "d1_feature_tracks"
    contract = PerceptionPluginContract(inputs=(FRONT_CAMERA_RGB_INPUT,), state_mode="pairwise", memory_required=True)
    state_key = "perception.d1_feature_tracks.history"

    def __init__(self, tracker) -> None:
        self.tracker = tracker

    def perceive(self, inputs):
        shared_memory = inputs.shared_memory
        state, tracks = self.tracker.update(shared_memory.get(self.state_key), inputs.require("frame", CameraFrame))
        shared_memory[self.state_key] = state
        if tracks is None:
            raise PerceptionPluginWarmingUp("no previous frame yet")
        FEATURE_TRACKS.write(shared_memory, tracks)
        return PerceptionEvidenceBatch()


class ProviderPlugin:
    """Hosts one provider: its state under the plugin's own key, its value at its publication."""

    contract = MemoryPluginContract()

    def __init__(self, plugin_id, provider, publication, **reads) -> None:
        self.plugin_id = plugin_id
        self.provider = provider
        self.publication = publication
        self.reads = reads  # each provider keyword and the publication it reads

    def update(self, context):
        shared_memory = context.shared_memory
        state_key = f"memory.{self.plugin_id}.state"
        inputs = read_understanding_inputs(context, since_ms=context.timestamp_ms - TICK_MS)
        reads = {name: publication.read(shared_memory) for name, publication in self.reads.items()}
        state, value = self.provider.update(shared_memory.get(state_key), inputs, **reads)
        shared_memory[state_key] = state
        self.publication.write(shared_memory, value)


class SeamPlugin:
    plugin_id = "seam_contract"
    contract = MemoryPluginContract()

    def update(self, context):
        shared_memory = context.shared_memory
        SEAM.write(shared_memory, compose_spatial_contract(
            frame_index=context.frame_index, timestamp_ms=context.timestamp_ms,
            contacts=CONTACTS.read(shared_memory), calibration=CALIBRATION.read(shared_memory),
            slam=SLAM.read(shared_memory), clearance=CLEARANCE_SCALE.read(shared_memory),
        ))


class RiskFilter(FirstActivePlan):
    """Passes the active candidate through unchanged and publishes its verdict."""

    plugin_id = "risk_filter"

    def plan(self, context, candidates):
        plan = super().plan(context, candidates)
        status = "feasible" if plan.status == "selected" else "no_candidate"
        FILTER.write(context.shared_memory, FilterOutcome(context.frame_index, status, None, None, "stub"))
        return plan


def propose_explore(context):
    contract, mission = SEAM.read(context.shared_memory), MISSION.read(context.shared_memory)
    envelope = contract.envelope
    widest = max(range(len(envelope.bearings)), key=lambda index: envelope.tau[index] - 2 * envelope.sigma[index])
    return ActionProposal(
        plugin_id="frontier_explorer", frame_id=context.frame_id, lifecycle="fresh", freshness="fresh",
        available=True, confidence=0.8, reason=f"{mission.phase}: widest lower-bound clearance",
        command=ProposedVehicleCommand(steering=envelope.bearings[widest], throttle=mission.creep_speed),
        source_refs=(SourceRef(kind="memory_record", id=SEAM.key),),
    )


def flow_cycle(verdicts: list) -> DecisionCycle:
    def propose_mission(context):
        verdicts.append(FILTER.read(context.shared_memory))  # the plan runs after proposal: last tick's
        frontiers = SEAM.read(context.shared_memory).graph.frontiers
        MISSION.write(context.shared_memory, Mission(
            frame_index=context.frame_index, phase="explore", active_plugin="frontier_explorer",
            target=frontiers[0].frontier_id if frontiers else None, serving=None, eps=0.02, creep_speed=0.15,
        ))
        return ActionProposal(
            plugin_id="mission_fsm", frame_id=context.frame_id, lifecycle="inactive", freshness="none",
            confidence=None, reason="names the plugin in charge", command=None,
        )

    return DecisionCycle(replace(
        decision_steps(),
        perception=PerceptionRunner.from_plugins({
            "d1_column_prior": ColumnPriorPlugin(ColumnModel()),
            "d1_feature_tracks": FeatureTrackPlugin(Tracker()),
        }),
        memory=MemoryRunner.from_plugins({
            "contact_monitor": ProviderPlugin("contact_monitor", ContactDetector(), CONTACTS,
                                              calibration=CALIBRATION, slam=SLAM),
            "embodiment_calibration": ProviderPlugin("embodiment_calibration", Calibrator(), CALIBRATION,
                                                     contacts=CONTACTS),
            "topometric_slam": ProviderPlugin("topometric_slam", Slam(), SLAM,
                                              calibration=CALIBRATION, contacts=CONTACTS, clearance=CLEARANCE_SCALE),
            "clearance_conformal": ProviderPlugin("clearance_conformal", Conformal(), CLEARANCE_SCALE,
                                                  slam=SLAM, contacts=CONTACTS),
            "seam_contract": SeamPlugin(),
        }),
        proposal=proposal_runner({"mission_fsm": propose_mission, "frontier_explorer": propose_explore}),
        plan=PlanRunner.from_plugins({"risk_filter": RiskFilter()}),
    ))


def tick(index: int, shared_memory: dict) -> DecisionFrameContext:
    at_ms = index * TICK_MS
    reading = SensorReading(FRONT_CAMERA_SENSOR_ID, "camera", at_ms, value=np.zeros((4, 6, 3), dtype=np.uint8))
    frame = SensorFrame(f"read-{index}", {FRONT_CAMERA_SENSOR_ID: reading}, at_ms, at_ms)
    return DecisionFrameContext(f"frame-{index}", index, at_ms, sensor_frame=frame, shared_memory=shared_memory)


class SpatialContractFlowTests(unittest.TestCase):
    def test_two_ticks_carry_the_providers_through_the_contract_to_a_plan(self) -> None:
        shared_memory: dict = {}
        verdicts: list = []
        cycle = flow_cycle(verdicts)

        first = cycle.run(tick(1, shared_memory))
        after_first = dict(shared_memory)
        second = cycle.run(tick(2, shared_memory))

        # Each value landed in a key its step may write: no plugin run failed.
        for result in (first, second):
            self.assertNotIn("error", [run.status for run in result.perception.plugin_runs])
            self.assertEqual(result.plan.status, "selected")
            self.assertEqual(result.plan.selector_id, "risk_filter")
            self.assertEqual(result.plan.command, ProposedVehicleCommand(steering=0.0, throttle=0.15))

        # The contract holds the camera-free parts of each provider's value.
        contract = SEAM.read(after_first)
        self.assertEqual(contract.kinematics, KINEMATICS)
        self.assertEqual(contract.graph, GRAPH)
        self.assertEqual(contract.envelope.sigma, (0.2, 0.4, 0.2))  # scaled by the conformal quantile
        self.assertEqual(contract.envelope.sigma_scale, 2.0)
        self.assertEqual(contract.flags, EpistemicFlags(cold_optics=False, unexcited_axes=("optical_f",),
                                                        aperture_limited=False))
        self.assertEqual(contract.needs, (NEED,))
        self.assertEqual(FILTER.read(after_first).status, "feasible")

        # Values read across steps arrive one tick late.
        self.assertEqual(read_boundary_prior(read_observation(after_first)).optics_epoch, 0)
        self.assertEqual(read_boundary_prior(read_observation(shared_memory)).optics_epoch, OPTICS.epoch)
        self.assertIsNone(FEATURE_TRACKS.read(after_first))
        self.assertEqual(FEATURE_TRACKS.read(shared_memory).previous_captured_at_ms, TICK_MS)
        self.assertIsNone(CONTACTS.read(after_first).events[0].attributed_to)
        self.assertEqual(CONTACTS.read(shared_memory).events[0].attributed_to, "frontier-1")
        self.assertEqual([None if verdict is None else verdict.frame_index for verdict in verdicts], [None, 1])

    def test_a_contract_with_no_producer_yet_is_unknown_rather_than_missing(self) -> None:
        contract = compose_spatial_contract(
            frame_index=0, timestamp_ms=0, contacts=None, calibration=None, slam=None, clearance=None,
        )

        self.assertEqual(contract.graph, PlaceGraph())
        self.assertEqual(contract.envelope, ClearanceEnvelope())
        self.assertTrue(contract.flags.cold_optics)
        self.assertIsNone(contract.kinematics)


if __name__ == "__main__":
    unittest.main()
