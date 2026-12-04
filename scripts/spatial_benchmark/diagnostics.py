"""Write side-by-side diagnostics while the benchmark runs its normal control loop."""

import json

from scripts.spatial_benchmark.handicapped import HANDICAPS
from scripts.spatial_benchmark.run import _slam_provider, run_trial


def run_diagnostic(kind, trial, sim, out, **options):
    """Instrument the provider call before any movement for that decision."""
    out.mkdir(parents=True, exist_ok=True)
    trace_name = "timeline" if kind == "evidence" else kind
    with (out / f"{trace_name}.jsonl").open("w", encoding="utf-8") as trace:
        instrumented = None

        def instrument(slam, trajectory, layout):
            nonlocal instrumented
            if kind == "evidence":
                from scripts.spatial_benchmark.evidence import EvidenceRecorder

                instrumented = EvidenceRecorder(slam, trajectory, layout, trace)
            elif kind == "streaks":
                from scripts.spatial_benchmark.streaks import StreakSlam

                instrumented = StreakSlam(slam, trajectory, trace)
            else:
                from scripts.spatial_benchmark.replay import ReplaySlam

                if options.get("slam_kind") == "keyframe":
                    reference = _slam_provider("handicapped", trajectory, handicaps=options.get("handicaps", HANDICAPS),
                                               zp_scope=options.get("zp_scope", "ray"))
                    instrumented = ReplaySlam(reference, trajectory, layout, trace, keyframe=slam)
                else:
                    instrumented = ReplaySlam(slam, trajectory, layout, trace)
            return instrumented

        def observe(result):
            instrumented.record_decision(result)

        grade = run_trial(trial, sim, out, instrument_slam=instrument,
                          observe_decision=observe if kind == "evidence" else None, **options)
    (out / f"{kind}-summary.json").write_text(json.dumps(instrumented.summary(), indent=2) + "\n", encoding="utf-8")
    return grade
