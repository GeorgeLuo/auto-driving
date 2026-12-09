"""Run the H1 arm with R06-1's eval worker, keeping completed trials on resume."""

import fcntl
import os
import subprocess
import sys
from pathlib import Path

TREE = Path(__file__).resolve().parents[3]
ROOT = TREE.parents[1]
OUT = ROOT / "runs/fixloop/H1/r1"
sys.path.insert(0, str(ROOT / "grok/batch-06/R06-1"))
import run_stage4 as stage4  # noqa: E402

stage4.HEADS = {"fix-H1": TREE}
stage4.SUITE = TREE / "scripts/agent_driving/eval_suite_v1.json"
stage4.OUT = OUT
stage4.LOGS = OUT / "logs"
stage4.PROGRESS = OUT / "eval-progress.txt"
stage4.INFRA = OUT / "infra.md"


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    with (OUT / "eval.lock").open("w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        commit = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=TREE, text=True).strip()
        commit_file = OUT / "eval.commit"
        if commit_file.exists() and commit_file.read_text().strip() != commit:
            raise SystemExit("existing eval output belongs to another commit")
        commit_file.write_text(commit + "\n")
        (OUT / "eval.pid").write_text(f"{os.getpid()}\n")
        done = OUT / "eval.done"
        jobs = [("fix-H1", seed, trial) for trial in stage4.trial_order() for seed in range(3)]
        if len(jobs) != 48:
            raise SystemExit(f"expected 48 jobs, got {len(jobs)}")
        if stage4.missing("eval", jobs):
            done.unlink(missing_ok=True)
            stage4.run_pool(jobs, "eval")
        if missing := stage4.missing("eval", jobs):
            raise SystemExit(f"missing trials: {missing}")
        stage4.note(f"EVAL_DONE {commit} {len(jobs)}/{len(jobs)}")
        done.write_text(f"{commit} {len(jobs)}/{len(jobs)}\n")


if __name__ == "__main__":
    main()
