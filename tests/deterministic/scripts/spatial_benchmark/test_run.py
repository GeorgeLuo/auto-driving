import unittest

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.cycle import DecisionCycle, DecisionSteps
from autonomy.decision_cycle.proposal.runner import ProposalRunner
from scripts.spatial_benchmark.run import PluginError, require_no_plugin_error


class RaisesOnce:
    plugin_id = "broken"

    def __init__(self):
        self.calls = 0

    def propose(self, context):
        self.calls += 1
        if self.calls == 1:
            raise ValueError("synthetic proposal failure")


class RunnerCheckTests(unittest.TestCase):
    def test_isolated_proposal_error_aborts_without_reinvoking_plugin(self):
        plugin = RaisesOnce()
        cycle = DecisionCycle(DecisionSteps(proposal=ProposalRunner.from_plugins({"broken": plugin})))
        result = cycle.run(DecisionFrameContext("d1", 1, 100, shared_memory={}))
        self.assertEqual(result.proposal.status, "ok")
        with self.assertRaisesRegex(PluginError, "proposal/broken: ValueError: synthetic proposal failure"):
            require_no_plugin_error(cycle, result)
        self.assertEqual(plugin.calls, 1)

    def test_empty_cycle_has_no_plugin_error(self):
        cycle = DecisionCycle()
        result = cycle.run(DecisionFrameContext("d1", 1, 100, shared_memory={}))
        require_no_plugin_error(cycle, result)
