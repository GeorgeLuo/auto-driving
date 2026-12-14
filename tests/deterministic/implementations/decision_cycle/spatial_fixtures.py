"""Small camera-free contracts for exercising traversal plugins."""

from math import pi

from autonomy.decision_cycle.action.publication import CONTROL_APPLICATIONS_KEY
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.shared.spatial_contract.publication import SEAM
from implementations.decision_cycle.memory.shared.spatial_contract.values import (
    ClearanceEnvelope, Frontier, Kinematics, OriginFix, Place, PlaceGraph, Portal, SpatialContract,
)
from implementations.decision_cycle.proposal.plugins.homing.plugin import PENDING_KEY
from implementations.decision_cycle.proposal.shared.traversal_strategy.publication import MISSION
from implementations.decision_cycle.proposal.shared.traversal_strategy.values import Mission


def envelope(tau=3.0, *, sigma=0.0, provenance="parallax_verified"):
    bearings = tuple(i * pi / 36 for i in range(-36, 36))
    size = len(bearings)
    return ClearanceEnvelope(bearings, (tau,) * size, (sigma,) * size, (provenance,) * size,
                             (False,) * size, (False,) * size)


def fix(x=0.0, z=0.0, heading=0.0):
    return OriginFix(x, z, heading, (0.0,) * 9, "ray_registration", 0, True)


def place(name, x, z=0.0):
    return Place(name, x, z, 0.0, (0.0,) * 9, (1.0,) * 8, is_origin=name == "origin")


def portal(a, b, *, blocked=0.0):
    return Portal(f"{a}:{b}", (a, b), 2.0, 0.0, 0.0, 1.0, 1, 0, 0, blocked, 0)


def frontier(name="edge", *, x=1.0, gain=1.0):
    return Frontier(name, "origin", x, 0.0, 0.0, "open_sector", gain, abs(x), 0.0, "open", 0, 0)


def contract(**fields):
    settings = {
        "frame_index": 1, "timestamp_ms": 100,
        "graph": PlaceGraph(places=(place("origin", 0),), current_place="origin", last_safe_place="origin"),
        "envelope": envelope(),
        "kinematics": Kinematics(1.0, 1.0, 2.0, 2.0, 0.0, 0.1, 1.0, 0.5),
        "origin_fix": fix(),
        **fields,
    }
    return SpatialContract(**settings)


def mission(phase="explore", plugin="frontier_explorer", target="edge"):
    return Mission(1, phase, plugin, target, None, 0.02, 0.15)


def context(shared, tick, seam, *, active=None):
    SEAM.write(shared, seam)
    if active is not None:
        MISSION.write(shared, active)
    return DecisionFrameContext(f"d{tick}", tick, tick * 100, shared_memory=shared)


def staged(shared):
    """The dock commit Homing staged this decision; it is confirmed only once its application is credited."""
    return shared[PENDING_KEY].commit


def publish(shared, candidate, *, applied=True, mode="autonomy", throttle=None):
    """The host's application of ``candidate``'s command, as the next decision reads it (a selected plan)."""
    command = candidate.command
    # An inactive proposal is not selected: the host's stop carries no proposer identity.
    metadata = {} if command is None else {"plugin_ids": [candidate.plugin_id], "proposal_ids": [candidate.proposal_id],
                                           "proposal_id": candidate.proposal_id, "plugin_id": candidate.plugin_id}
    control = AutonomyControl(steering=0.0 if command is None else command.steering,
                              throttle=(0.0 if command is None else command.throttle) if throttle is None else throttle,
                              metadata=metadata)
    shared[CONTROL_APPLICATIONS_KEY] = (ControlApplication(candidate.frame_id, mode, applied, "applied", control),)
