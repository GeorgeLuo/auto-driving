from pathlib import Path
import tempfile
import unittest

from scripts.spatial_benchmark.run import MAPS_DIR, load_suite, run_trial
from scripts.spatial_benchmark.simulator import launch, resolve_sim_binary


class NativeBenchmarkTests(unittest.TestCase):
    def test_v1_passes_the_spec_grade(self):
        try:
            binary = resolve_sim_binary()
        except FileNotFoundError as exc:
            self.skipTest(str(exc))
        trial = next(trial for trial in load_suite("eval_suite_v1") if trial.trial_id == "V1")
        out = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with launch(MAPS_DIR / f"{trial.map_name}.json", sim_bin=binary) as simulator:
            summary = run_trial(trial, simulator, out)
        self.assertTrue(summary["spec"]["passed"], summary["spec"])
