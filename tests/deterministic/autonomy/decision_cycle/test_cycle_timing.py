"""Each cycle's timing: its total, each step call's, and each applied plugin's."""

from __future__ import annotations

import unittest

from autonomy.decision_cycle.activation import STEPS
from autonomy.decision_cycle.action.runner import ActionRunner
from autonomy.decision_cycle.action.selected import SelectedAction
from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle, DecisionSteps
from autonomy.decision_cycle.observation.runner import ObservationRunner
from autonomy.decision_cycle.plan.runner import PlanRunner
from autonomy.decision_cycle.proposal.result import ProposalResult
from autonomy.decision_cycle.steps import decision_steps
from autonomy.runtime.plugin_loader import INSTALLED_PACKAGE
from autonomy.vehicle import SensorFrame
from implementations.decision_cycle.catalog import packaged_activation
from tests.support.action_fixtures import plan_runner


def _context(index: int, shared_memory: dict) -> DecisionFrameContext:
    frame_id = f"frame_{index:03d}"
    return DecisionFrameContext(
        frame_id,
        index,
        100 + index,
        shared_memory=shared_memory,
        sensor_frame=SensorFrame(
            read_id=frame_id, readings={}, started_at_ms=100, completed_at_ms=100
        ),
    )


class CycleTimingTests(unittest.TestCase):
    def setUp(self) -> None:
        self.steps = decision_steps(
            {step: packaged_activation(step) for step in STEPS}, source=INSTALLED_PACKAGE
        )
        self.shared: dict = {}

    def test_a_cycle_times_every_step_and_applied_plugin_with_one_total(self) -> None:
        result = DecisionCycle(self.steps).run(_context(0, self.shared))

        timing = result.timing
        self.assertEqual([entry["step"] for entry in timing["steps"]], list(STEPS))
        self.assertEqual(result.duration_ms, timing["duration_ms"])
        self.assertEqual(result.to_dict()["timing"], timing)
        for entry in timing["steps"]:
            with self.subTest(step=entry["step"]):
                runner = getattr(self.steps, entry["step"])
                # The cycle times the step call; the runner keeps only its plugins' times.
                self.assertEqual(entry["plugins"], runner.plugin_timing())
                self.assertNotIn("last_duration_ms", runner.status())
                self.assertEqual(
                    [plugin["plugin_id"] for plugin in entry["plugins"]], list(runner.plugin_ids)
                )
                self.assertIsInstance(entry["duration_ms"], float)
                self.assertGreaterEqual(timing["duration_ms"], entry["duration_ms"])
                for plugin in entry["plugins"]:
                    self.assertGreaterEqual(entry["duration_ms"], plugin["duration_ms"])

    def test_the_cycle_times_any_step_callable_and_not_an_empty_slot(self) -> None:
        steps = DecisionSteps(perception=lambda context: None)
        timing = DecisionCycle(steps).run(_context(0, {})).timing

        [perception, *empty] = timing["steps"]
        self.assertEqual(perception["step"], "perception")
        self.assertIsInstance(perception["duration_ms"], float)
        self.assertEqual(perception["plugins"], [])
        self.assertEqual(
            empty,
            [{"step": step, "duration_ms": None, "plugins": []} for step in STEPS[1:]],
        )

    def test_a_skipped_plan_plugin_has_no_time_for_that_cycle(self) -> None:
        """Regression: a skipped plan kept the previous cycle's time and error."""

        class Raises:
            plugin_id = "raises"

            def plan(self, context, candidates):
                raise RuntimeError("plan failed")

        plan = PlanRunner.from_plugins({"raises": Raises()})
        ok = ProposalResult(frame_id="frame_000", status="ok")
        self.assertIsNone(plan(_context(0, {}), ok))
        [ran] = plan.plugin_timing()
        self.assertIsInstance(ran["duration_ms"], float)
        self.assertIn("plan failed", ran["error"])

        failed = ProposalResult(frame_id="frame_001", status="error", reason="step_internal_error")
        self.assertIsNone(plan(_context(1, {}), failed))
        self.assertEqual((plan.run_count, plan.failure_count), (1, 1))
        self.assertEqual(
            plan.plugin_timing(),
            [{"plugin_id": "raises", "duration_ms": None, "error": None}],
        )

    def test_a_raising_plugin_keeps_its_time_and_error(self) -> None:
        class Raises:
            plugin_id = "raises"

            def observe(self, context, perception):
                raise RuntimeError("observation failed")

        runner = ObservationRunner.from_plugins({"raises": Raises()})
        with self.assertRaises(RuntimeError):
            runner(_context(0, {}), None)

        [plugin] = runner.plugin_timing()
        self.assertEqual(plugin["plugin_id"], "raises")
        self.assertIsInstance(plugin["duration_ms"], float)
        self.assertIn("observation failed", plugin["error"])
        self.assertEqual((runner.run_count, runner.failure_count), (1, 1))

    def test_invalid_action_holds_and_the_next_call_clears_the_plugin_error(self) -> None:
        class Gate(SelectedAction):
            plugin_id = "gate"

            def decide(self, context, plan, *, error_reason=None):
                if context.frame_index == 0:
                    return None
                return super().decide(context, plan, error_reason=error_reason)

        action = ActionRunner.from_plugins({"gate": Gate()})
        held = action(_context(0, {}), None, None)
        self.assertEqual((held.authority.gate_id, held.reason), ("hold", "step_internal_error"))
        self.assertIn("ActionDecision", action.last_error)
        self.assertEqual(action.plugin_timing()[0]["error"], action.last_error)

        context = _context(1, {})
        plan = plan_runner()
        recovered = action(context, None, plan(context, None))
        self.assertEqual(recovered.status, "ok")
        self.assertEqual(recovered.authority.gate_id, "gate")
        self.assertEqual((action.run_count, action.failure_count), (2, 1))
        self.assertIsNone(action.last_error)
        self.assertIsNone(action.plugin_timing()[0]["error"])

    def test_reset_clears_plugin_times_and_memory_reports_its_reset(self) -> None:
        DecisionCycle(self.steps).run(_context(0, self.shared))

        for step in ("perception", "proposal"):
            with self.subTest(step=step):
                runner = getattr(self.steps, step)
                runner.reset(self.shared)
                self.assertEqual(
                    runner.plugin_timing(),
                    [
                        {"plugin_id": plugin_id, "duration_ms": None, "error": None}
                        for plugin_id in runner.plugin_ids
                    ],
                )

        self.steps.memory.reset(self.shared)
        memory = self.steps.memory.plugin_timing()
        self.assertEqual(
            [plugin["plugin_id"] for plugin in memory],
            list(self.steps.memory.plugin_ids),
        )
        for plugin in memory:
            self.assertIsInstance(plugin["duration_ms"], float)


if __name__ == "__main__":
    unittest.main()
