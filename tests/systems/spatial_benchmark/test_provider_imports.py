"""Check provider imports before a benchmark or plugin host has loaded."""

import subprocess
import sys
import unittest


class ProviderImportTests(unittest.TestCase):
    def test_keyframe_import_is_independent_of_hosts_strategy_and_benchmark(self):
        subprocess.run([sys.executable, "-c", """
import sys
import implementations.decision_cycle.memory.providers.keyframe

forbidden = (
    "scripts.spatial_benchmark",
    "implementations.decision_cycle.proposal",
    "implementations.decision_cycle.plan",
    "implementations.decision_cycle.memory.plugins",
    "implementations.decision_cycle.perception.plugins",
)
loaded = sorted(name for name in sys.modules if name.startswith(forbidden))
if loaded:
    raise AssertionError(loaded)
"""], check=True)
