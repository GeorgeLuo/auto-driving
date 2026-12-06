"""Run a benchmark suite with oracle, handicapped or keyframe SLAM.

    python3 -m scripts.spatial_benchmark run --suite eval_suite_v1 [--trial V1 ...] [--sim-bin PATH] [--out DIR]

Results go to ``runtime/spatial_benchmark/<suite>/<stamp>/``: one folder per
trial with ``trace.jsonl`` and ``summary.json``, and a suite ``summary.json``.
"""

from __future__ import annotations

import argparse
import json
import time
from pathlib import Path

from scripts.spatial_benchmark.handicapped import HANDICAPS
from scripts.spatial_benchmark.run import MAPS_DIR, SUITES, load_suite, run_trial
from scripts.spatial_benchmark.simulator import launch

RUNTIME = Path(__file__).resolve().parents[2] / "runtime" / "spatial_benchmark"


def main() -> None:
    parser = argparse.ArgumentParser(prog="python3 -m scripts.spatial_benchmark")
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run", help="run a suite or some of its trials")
    run.add_argument("--suite", choices=sorted(SUITES), required=True)
    run.add_argument("--slam", choices=("oracle", "keyframe", "handicapped"), default="oracle")
    run.add_argument("--handicap", help="comma-separated handicaps: range,parallax,registration (default: all)")
    run.add_argument("--zp-scope", choices=("ray", "braking"), help="provisional-evidence scope (default: ray)")
    run.add_argument("--trial", action="append", default=[], help="a trial id; repeat to run several")
    run.add_argument("--sim-bin", help="automa-native-sim; defaults to $AUTOMA_NATIVE_SIM_BIN")
    run.add_argument("--out", type=Path, help="results folder")
    run.add_argument("--render-every", type=int, metavar="N", help="write a debug PNG every N decisions and at the end")
    run.add_argument("--strict", action="store_true", help="end at the strict grading window")
    run.add_argument("--diagnostic", choices=("streaks", "replay", "evidence"), help="record a safety audit, paired replay or bottleneck timeline")
    view = commands.add_parser("view", help="draw evidence recordings against the spec grade")
    view.add_argument("--pure", type=Path, action="append", default=[], help="pure-oracle evidence directory")
    view.add_argument("--handicapped", type=Path, action="append", default=[], help="handicapped-oracle evidence directory")
    view.add_argument("--keyframe", type=Path, action="append", default=[], help="keyframe evidence directory")
    view.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "view":
        from scripts.spatial_benchmark.view import render

        render({"pure": args.pure, "handicapped": args.handicapped, "keyframe": args.keyframe}, args.out)
        print(f"view: {args.out / 'index.html'}")
        return
    handicapped_reference = args.slam == "handicapped" or (args.slam == "keyframe" and args.diagnostic == "replay")
    if not handicapped_reference and (args.handicap is not None or args.zp_scope is not None):
        parser.error("--handicap and --zp-scope require handicapped driving or shadow SLAM")
    handicaps = HANDICAPS if args.handicap is None else frozenset(args.handicap.split(","))
    if handicaps - HANDICAPS:
        parser.error("--handicap accepts only range,parallax,registration")
    options = dict(render_every=args.render_every, slam_kind=args.slam, strict_only=args.strict,
                   handicaps=handicaps, zp_scope=args.zp_scope or "ray")
    if args.diagnostic == "streaks" and args.slam != "keyframe":
        parser.error("streaks requires --slam keyframe")
    if args.render_every is not None and args.render_every <= 0:
        parser.error("--render-every must be positive")
    trials = [trial for trial in load_suite(args.suite) if not args.trial or trial.trial_id in args.trial]
    if not trials:
        parser.error("no trial matches")
    out = args.out or RUNTIME / args.suite / time.strftime("%Y%m%d-%H%M%S")
    summaries = []
    with launch(MAPS_DIR / f"{trials[0].map_name}.json", sim_bin=args.sim_bin) as sim:
        for trial in trials:
            started = time.perf_counter()
            trial_out = out / trial.trial_id
            if args.diagnostic:
                from scripts.spatial_benchmark.diagnostics import run_diagnostic

                summary = run_diagnostic(args.diagnostic, trial, sim, trial_out, **options)
            else:
                summary = run_trial(trial, sim, trial_out, **options)
            summary["seconds"] = round(time.perf_counter() - started, 1)
            summaries.append(summary)
            spec = summary["spec"]
            if args.strict:
                print(f"{trial.trial_id:4s} {trial.map_name:46s} spec={'PASS' if spec['passed'] else 'fail'} "
                      f"coverage={spec['coverage']:.3f} contacts={spec['contacts']} return={spec['return_distance_m']:.2f}m "
                      f"stop={spec['stopped_decisions']} end={summary['strict_termination']}@{spec['decisions']} "
                      f"failed={spec['failed_checks']} ({summary['seconds']}s)", flush=True)
            else:
                slack, legacy = summary["slack"], summary["legacy"] or {}
                print(f"{trial.trial_id:4s} {trial.map_name:46s} spec={'PASS' if spec['passed'] else 'fail'} "
                      f"slack={'PASS' if slack['passed'] else 'fail'} coverage={spec['coverage']:.3f} contacts={spec['contacts']} "
                      f"return={spec['return_distance_m']:.2f}m stop={spec['stopped_decisions']} "
                      f"end={summary['termination']}@{slack['decisions']} "
                      f"legacy_full={legacy.get('full_success')} failed={spec['failed_checks']} ({summary['seconds']}s)",
                      flush=True)
    (out / "summary.json").write_text(json.dumps({"suite": args.suite, "slam": args.slam, "trials": summaries}, indent=2) + "\n",
                                      encoding="utf-8")
    print(f"results: {out}")


if __name__ == "__main__":
    main()
