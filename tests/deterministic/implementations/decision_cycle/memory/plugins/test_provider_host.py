from dataclasses import replace
import unittest

from autonomy.decision_cycle.action.publication import write_host_inputs
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.memory.runner import MemoryRunner
from autonomy.runtime.control import AutonomyControl
from autonomy.runtime.execution import ControlApplication
from implementations.decision_cycle.memory.plugins.embodiment_calibration.plugin import EmbodimentCalibration
from implementations.decision_cycle.memory.shared.spatial_understanding.publication import CALIBRATION
from implementations.decision_cycle.memory.shared.spatial_understanding.values import Calibration
from implementations.decision_cycle.perception.shared.spatial_understanding.values import Optics
from tests.deterministic.implementations.decision_cycle.spatial_fixtures import contract


class SpeedProvider:
    """Publish a gain based on retained state and the host's applied inputs."""

    def __init__(self, calibration):
        self.calibration = calibration

    def update(self, state, inputs, *, contacts):
        samples = 0 if state is None else state
        gain = samples + sum(item.control.throttle for item in inputs.controls or ())
        return samples + 1, replace(self.calibration, kinematics=replace(self.calibration.kinematics, forward_gain=gain))


class ProviderHostTests(unittest.TestCase):
    def test_memory_runner_returns_host_state_and_applied_interval_to_the_provider(self):
        optics = Optics(320, 0, 0, 0, (0.0,) * 16, 1)
        calibration = Calibration(optics, contract().kinematics, False, (), ())
        plugin = EmbodimentCalibration(provider=SpeedProvider(calibration))
        runner = MemoryRunner.from_plugins({plugin.plugin_id: plugin})
        shared = {}
        first = ControlApplication("prior", "autonomy", True, "applied", AutonomyControl(throttle=0.25),
                                   delivered_at_ms=90)
        following = ControlApplication("d1", "autonomy", True, "applied", AutonomyControl(throttle=0.5),
                                       delivered_at_ms=110)
        for tick, applications, expected in ((1, (first,), 0.25), (2, (first, following), 1.75)):
            write_host_inputs(shared, mode="autonomy", user_steering=None, user_throttle=None,
                              control_applications=applications)
            runner.update(DecisionFrameContext(f"d{tick}", tick, tick * 100, shared_memory=shared))
            self.assertAlmostEqual(CALIBRATION.read(shared).kinematics.forward_gain, expected)
