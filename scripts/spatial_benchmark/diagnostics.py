"""Write side-by-side diagnostics while the benchmark runs its normal control loop."""

import json

from scripts.spatial_benchmark.run import run_trial


def run_diagnostic(kind, trial, sim, out, **options):
    """Instrument the provider call before any movement for that decision."""
    out.mkdir(parents=True, exist_ok=True)
    with (out / f"{kind}.jsonl").open("w", encoding="utf-8") as trace:
        instrumented = None

        def instrument(slam, trajectory, layout):
            nonlocal instrumented
            if kind == "streaks":
                from scripts.spatial_benchmark.streaks import StreakSlam

                instrumented = StreakSlam(slam, trajectory, trace)
            else:
                from scripts.spatial_benchmark.replay import ReplaySlam

                instrumented = ReplaySlam(slam, trajectory, layout, trace)
            return instrumented

        grade = run_trial(trial, sim, out, instrument_slam=instrument, **options)
    (out / f"{kind}-summary.json").write_text(json.dumps(instrumented.summary(), indent=2) + "\n", encoding="utf-8")
    return grade
