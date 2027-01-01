"""Drive the cases of a native-sim-check report with several camera-only policies.

Every policy starts from the same place with the same schedule. Each drive gets
a new policy process, which receives camera images and simulated time through a
pipe and nothing else. The drives stay on disk as tapes. native-sim-compare then
replays them and pairs the outcomes. See docs/compare.md.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import os
import re
import selectors
import shlex
import shutil
import signal
import statistics
import subprocess
import sys
import time
from collections.abc import Sequence
from contextlib import suppress
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from lockstep import Action, LockstepError, Observation, Trial, check_schedule, checked_cases, drive, fnv32, launch

HOST = Path(__file__).resolve().with_name("policy_host.py")
DRIVE, COMPARE = "native-sim-lockstep", "native-sim-compare"
MAX_POLICIES = 4
MAX_DRIVES = 2000
MAX_STEPS = 5_000_000  # of all drives together
MAX_REPLY = 4096
MAX_LOG = 65536


class PolicyError(RuntimeError):
    """The policy could not start, ended early, took too long or gave an invalid action."""


class Stopped(RuntimeError):
    """The comparison cannot continue, but the finished drives remain valid."""


@dataclass(frozen=True)
class Candidate:
    """One policy to compare."""

    name: str
    command: tuple[str, ...]
    file: Path | None = None
    sha256: str | None = None


class Interrupt:
    """Request cancellation without throwing out of process creation or cleanup."""

    requested = False

    def request(self, *_: object) -> None:
        self.requested = True

    def check(self) -> None:
        if self.requested:
            raise Stopped("Interrupted")


@dataclass(frozen=True)
class Setup:
    """What every drive has in common."""

    simulator: tuple[str, ...]
    decisions: int
    steps: int
    delay: int
    repeats: int
    timeout: float
    interrupt: Interrupt = field(default_factory=Interrupt)

    @property
    def compare(self) -> list[str]:
        """The tool that reads the evidence comes with the simulator, as a program or in the app."""
        return [*self.simulator[:-1], self.simulator[-1].removesuffix(DRIVE) + COMPARE]


def say(text: str) -> None:
    """Report progress at once. A reader that goes away does not end the comparison."""
    try:
        print(text, flush=True)
    except BrokenPipeError:
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())


def count(number: int, one: str, many: str = "") -> str:
    return f"{number} {one if number == 1 else many or one + 's'}"


def readable(text: str, limit: int = 300) -> str:
    """Make foreign text safe for one line of a terminal or report."""
    line = "".join(c if c.isprintable() else " " for c in text).strip()
    return line if len(line) <= limit else line[:limit - 3] + "..."


def last_line(log: bytes) -> str:
    """The last line of a Python traceback names the error."""
    lines = log.decode(errors="replace").split("\n")
    return next((readable(line) for line in reversed(lines) if line.strip()), "")


def read_action(line: bytes) -> Action:
    """Accept exactly the three controls, each in its range."""
    def distinct(fields: list[tuple[str, Any]]) -> dict[str, Any]:
        if len(dict(fields)) != len(fields):
            raise ValueError
        return dict(fields)

    try:
        reply = json.loads(line.decode(), object_pairs_hook=distinct)
        if not isinstance(reply, dict) or set(reply) != {"motion", "steering", "throttle"}:
            raise ValueError
    except (ValueError, RecursionError):
        raise PolicyError(f"Expected an action, got {readable(line.decode(errors='replace'), 80)}") from None
    if reply["motion"] not in ("forward", "reverse", "none"):
        raise PolicyError(f"motion must be forward, reverse or none, not {readable(str(reply['motion']), 80)}")
    for key, low in (("steering", -1), ("throttle", 0)):
        value = reply[key]
        if type(value) not in (int, float) or not low <= value <= 1:
            raise PolicyError(f"{key} must be a number from {low} to 1, not {readable(str(value), 80)}")
    return Action(reply["motion"], float(reply["steering"]), float(reply["throttle"]))


class PolicyProcess:
    """One process per drive. Bound the wait, action size and diagnostic buffer independently."""

    def __init__(self, command: Sequence[str], setup: Setup) -> None:
        self._command, self._timeout = command, setup.timeout
        self._interrupt = setup.interrupt
        self.log = b""

    def __enter__(self) -> PolicyProcess:
        self._interrupt.check()
        try:
            # Keep Ctrl+C in the runner, which also cleans up the policy's helpers.
            self._process = subprocess.Popen(self._command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                             stderr=subprocess.PIPE, start_new_session=True, bufsize=0)
        except OSError as error:
            raise PolicyError(f"Cannot start: {error}") from None
        process = self._process
        assert process.stdin and process.stdout and process.stderr
        self._pipes = selectors.DefaultSelector()
        os.set_blocking(process.stdin.fileno(), False)
        self._pipes.register(process.stdout, selectors.EVENT_READ)
        self._pipes.register(process.stderr, selectors.EVENT_READ)
        return self

    def __call__(self, view: Observation) -> Action:
        header = {"type": "observation", "frameIndex": view.frame_index, "simulationTimeSeconds": view.seconds,
                  "simulationTimeMs": view.milliseconds, "width": view.width, "height": view.height,
                  "bytes": len(view.rgb)}
        return read_action(self._exchange(json.dumps(header).encode() + b"\n" + view.rgb))

    def _send(self, fd: int, pending: memoryview) -> memoryview:
        """Write what fits now. On a closed pipe, keep draining the policy's diagnostics."""
        try:
            pending = pending[os.write(fd, pending):]
        except BlockingIOError:
            return pending
        except BrokenPipeError:
            self._pipes.unregister(fd)
            return pending
        if not pending:
            self._pipes.unregister(fd)
        return pending

    def _receive(self, key: selectors.SelectorKey, line: bytes, *, sent: bool) -> bytes:
        data = os.read(key.fd, MAX_LOG)
        if not data:
            self._pipes.unregister(key.fd)
        elif key.fileobj is self._process.stderr:
            self.log = (self.log + data)[-MAX_LOG:]
        else:
            line += data
            if not sent or b"\n" in line[:-1]:
                raise PolicyError("Expected just one action per observation")
            if len(line) > MAX_REPLY:
                raise PolicyError("The action is too long")
        return line

    def _wait_slice(self, deadline: float, message: str) -> float:
        # Python retries interrupted I/O. Bound only the sleep, keeping the
        # original deadline even if the policy never responds or exits.
        self._interrupt.check()
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise PolicyError(message)
        return min(remaining, 0.1)

    def _exchange(self, image: bytes = b"") -> bytes:
        """Send a frame and read one line, or close the input and require a clean exit.

        A policy may print diagnostics while it is reading the pixels. Drain
        both outputs during writes, even if the policy never reads another byte.
        """
        process = self._process
        assert process.stdin
        if image:
            self._pipes.register(process.stdin, selectors.EVENT_WRITE)
        else:
            process.stdin.close()
        deadline = time.monotonic() + self._timeout
        pending, line = memoryview(image), b""
        timeout = f"No action within {self._timeout:g} s" if image else f"Did not stop within {self._timeout:g} s"
        while self._pipes.get_map():
            for key, _ in self._pipes.select(self._wait_slice(deadline, timeout)):
                if key.fileobj is process.stdin:
                    pending = self._send(key.fd, pending)
                else:
                    line = self._receive(key, line, sent=bool(image) and not pending)
                    if line.endswith(b"\n"):
                        return line
        while True:
            try:
                status = process.wait(timeout=self._wait_slice(deadline, timeout))
                break
            except subprocess.TimeoutExpired:
                continue
        if status or image:
            raise PolicyError((last_line(self.log) if status else "") or
                              (f"Exit status {status}" if status else "Ended before the drive was over"))
        return b""

    def __exit__(self, error: object, *_: object) -> None:
        process = self._process
        assert process.stdin and process.stdout and process.stderr
        try:
            if error is None:
                self._exchange()
        finally:
            self._pipes.close()
            if process.returncode is None:
                with suppress(ProcessLookupError):
                    os.killpg(process.pid, signal.SIGKILL)
            process.stdin.close()
            process.stdout.close()
            process.stderr.close()
            process.wait()


def digest_of(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read_policy(text: str) -> Candidate:
    """Read FILE.py, NAME=FILE.py or NAME=COMMAND."""
    name, named, value = text.partition("=")
    if not named:
        name, value = Path(text).stem, text
    if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.+-]{0,39}", name):
        raise ValueError(f"Policy names can have up to 40 letters, digits and _ . + -, unlike {readable(name, 60)}")
    path = Path(value)
    if path.suffix == ".py" and path.is_file():
        return Candidate(name, (sys.executable, "-B", str(HOST), str(path.resolve())), path.resolve(), digest_of(path))
    words = shlex.split(value)
    if not named or not words or not shutil.which(words[0]):
        raise ValueError(f"Expected FILE.py, NAME=FILE.py or NAME=COMMAND, not {readable(text, 120)}")
    return Candidate(name, tuple(words))


def read_policies(texts: Sequence[str], setup: Setup) -> list[Candidate]:
    """Read all policies and let each one load, so that a broken one stops us before the first drive."""
    if len(texts) > MAX_POLICIES:
        raise ValueError(f"Compare at most {MAX_POLICIES} policies at once")
    candidates = [read_policy(text) for text in texts]
    if len({candidate.name.lower() for candidate in candidates}) < len(candidates):
        raise ValueError("Two policies have the same name. Use NAME=FILE.py")
    for candidate in candidates:
        try:
            with PolicyProcess(candidate.command, setup):
                pass  # Validate loading and shutdown without delivering an observation.
        except PolicyError as error:
            raise ValueError(f"{candidate.name} does not load: {error}") from error
    return candidates


def label(case: dict[str, Any]) -> dict[str, Any]:
    """What the evidence says about a case. A report can come from elsewhere, so accept plain words only."""
    words = {"id": case["id"], "map": case["map"], "levels": case["levels"],
             "warnings": [problem["code"] for problem in case["problems"]]}
    for word in (words["id"], words["map"], *words["levels"], *words["levels"].values(), *words["warnings"]):
        if not re.fullmatch(r"[A-Za-z0-9_.,+=-]{1,200}", word):
            raise ValueError("Unexpected name in the native-sim-check report")
    suffix = "".join(f",{key}={value}" for key, value in sorted(words["levels"].items()))
    if words["id"] != words["map"] + suffix:
        raise ValueError("Case name and conditions disagree in the native-sim-check report")
    return words


def select_cases(report: Path, names: Sequence[str]) -> tuple[list[Trial], dict[str, Any]]:
    """Validate the check and pick its usable cases, with the labels that stay on our side."""
    data = report.read_bytes()
    trials = checked_cases(report, data=data)
    cases = {case["id"]: case for case in json.loads(data)["cases"]}
    try:
        labels = {name: label(case) for name, case in cases.items()}
        unusable = [{"id": name, "problems": labels[name]["warnings"]} for name, case in cases.items()
                    if case["status"] == "error"]
        for name in names:
            if name not in cases:
                raise ValueError(f"The check has no case {readable(name, 200)}")
            if cases[name]["status"] == "error":
                raise ValueError(f"{name} cannot be driven: {', '.join(labels[name]['warnings'])}")
        if names:
            trials = [trial for trial in trials if trial[0] in names]
        selected = [labels[name] | {"firstJpegFnv32": cases[name]["exposures"][0]["jpegFnv32"],
                                    "image": cases[name]["image"], "mapSha256": digest_of(scene)}
                    for name, scene, _ in trials]
    except (KeyError, IndexError, TypeError, AttributeError) as error:
        raise ValueError("Incomplete native-sim-check report") from error
    if not trials:
        raise ValueError("The check has no usable case")
    return trials, {"reportSha256": hashlib.sha256(data).hexdigest(), "cases": len(cases), "unusable": unusable,
                    "selected": selected}


def check_first_image(simulator: Sequence[str], trial: Trial, expected: int) -> None:
    """Require a matching first JPEG with the chosen build and assets."""
    name, scene, options = trial
    done = subprocess.run([*simulator, str(scene), *options, "--format", "jpeg"], input=b'{"type":"observe"}\n',
                          capture_output=True, timeout=120, check=False)
    if done.returncode:
        raise ValueError(f"{name}: {readable(done.stderr.decode(errors='replace'))}")
    _, header, image = done.stdout.split(b"\n", 2)
    if json.loads(header).get("bytes") != len(image) or fnv32(image) != expected:
        raise ValueError(f"The first image of {name} differs from the check. Check the maps again with this build")


def check_workload(setup: Setup, cases: int, policies: int, most: int) -> int:
    """Count the drives before any of them starts."""
    drives = cases * policies * setup.repeats
    if drives > most:
        raise ValueError(f"{count(cases, 'case')} x {count(policies, 'policy', 'policies')} x "
                         f"{count(setup.repeats, 'repeat')} make {drives} drives, more than {most}. Use fewer, or try "
                         "--case, --repeats or --max-drives")
    if drives * setup.decisions * setup.steps > MAX_STEPS:
        raise ValueError(f"{drives} drives of {setup.decisions * setup.steps} steps exceed {MAX_STEPS} steps in total")
    return drives


def run_drive(setup: Setup, trial: Trial, candidate: Candidate, tape: Path) -> tuple[dict[str, Any], dict[str, Any], bytes]:
    """Drive one case once. Return the record, its wall clock timing and what the policy printed."""
    _, scene, options = trial
    record: dict[str, Any] = {"status": "complete", "decisions": 0, "firstImageSha256": None, "digest": None}
    wall: list[float] = []
    policy = PolicyProcess(candidate.command, setup)

    def decide(view: Observation) -> Action:
        record["firstImageSha256"] = record["firstImageSha256"] or hashlib.sha256(view.rgb).hexdigest()
        started = time.perf_counter()
        action = policy(view)
        wall.append(time.perf_counter() - started)
        return action

    started = time.perf_counter()
    try:
        with launch(setup.simulator, scene, *options, "--tape", str(tape)) as sim, policy:
            record["digest"] = drive(sim, decide, setup.decisions, setup.steps, setup.delay)
    except PolicyError as error:
        record |= {"status": "failed", "stage": "policy", "reason": str(error)}
    except (LockstepError, OSError) as error:
        record |= {"status": "failed", "stage": "simulator", "reason": readable(str(error))}
    record["decisions"] = len(wall)
    if tape.is_file():
        # Tie this record to its tape. The outcomes themselves stay with native-sim-compare.
        record["trace32"] = json.loads(tape.read_bytes())["evaluator"]["trace32"]
    milliseconds = [round(1000 * seconds, 3) for seconds in wall]
    timing = {"driveSeconds": round(time.perf_counter() - started, 3),
              "decisionMs": {"first": milliseconds[0], "median": round(statistics.median(milliseconds), 3),
                             "max": max(milliseconds)} if wall else None}
    return record, timing, policy.log


class Evidence:
    """A new directory that holds a valid record after every drive, also if nothing follows."""

    def __init__(self, directory: Path, setup: Setup, candidates: Sequence[Candidate], check: dict[str, Any]) -> None:
        directory.mkdir()
        self.directory = directory
        self._maps = {case["id"]: case["mapSha256"] for case in check["selected"]}
        self._planned = len(check["selected"]) * len(candidates) * setup.repeats
        self.drives: list[tuple[dict[str, Any], dict[str, Any]]] = []  # record and wall timing
        self._begun, self._latest = 0, (directory, directory)
        policies = [{"name": c.name, "file": c.file.name, "sha256": c.sha256} if c.file
                    else {"name": c.name, "command": readable(shlex.join(c.command))} for c in candidates]
        schedule = {"decisions": setup.decisions, "steps": setup.steps, "delay": setup.delay, "repeats": setup.repeats}
        self._header = {"schemaVersion": 1, "kind": "policy-runs", "classification": "non-sensor", "schedule": schedule,
                        "policies": policies, "check": check}
        self._save()

    def add(self, key: dict[str, Any], setup: Setup, trial: Trial, candidate: Candidate) -> dict[str, Any]:
        """Run one drive and keep its tape and anything that the policy printed."""
        name = f"{trial[0]}/{candidate.name}-{key['repeat']}"
        tape, text = f"tapes/{name}.json", f"logs/{name}.txt"
        path, printed = self.directory / tape, self.directory / text
        self._begun, self._latest = len(self.drives) + 1, (path, printed)
        path.parent.mkdir(parents=True, exist_ok=True)

        def verify_inputs() -> None:
            setup.interrupt.check()
            check_unchanged(trial[1], self._maps[trial[0]])
            if candidate.file and candidate.sha256:
                check_unchanged(candidate.file, candidate.sha256)

        verify_inputs()
        record, timing, log = run_drive(setup, trial, candidate, path)
        verify_inputs()
        record |= {"tape": tape if path.is_file() else None, "log": text if log else None}
        if log:
            printed.parent.mkdir(parents=True, exist_ok=True)
            printed.write_bytes(log)
        self.drives.append((key | record, key | timing))
        self._save()
        return record

    def settle(self) -> None:
        """After an interruption, drop the files of a drive that did not make it into the record."""
        if self._begun > len(self.drives):
            for path in self._latest:
                path.unlink(missing_ok=True)
        self._save()

    def wall_times(self) -> str:
        """Typical thinking time of each policy. It is no part of the comparison."""
        times: dict[str, list[float]] = {}
        for _, timing in self.drives:
            if timing["decisionMs"]:
                times.setdefault(timing["policy"], []).append(timing["decisionMs"]["median"])
        return ", ".join(f"{name} {statistics.median(values):.1f} ms" for name, values in times.items()) or "none"

    def _save(self) -> None:
        complete = len(self.drives) == self._planned
        self._write("runs.json", self._header | {"complete": complete, "runs": [record for record, _ in self.drives]})
        self._write("timing.json", {"note": "Wall clock measurements. They differ from run to run.",
                                    "runs": [timing for _, timing in self.drives]})

    def _write(self, name: str, document: dict[str, Any]) -> None:
        part = self.directory / f".{name}.part"
        part.write_text(json.dumps(document, indent=1) + "\n")
        part.replace(self.directory / name)


def check_unchanged(path: Path, digest: str) -> None:
    """An edit would mix two maps or policies under one name."""
    with suppress(OSError):
        if digest_of(path) == digest:
            return
    raise Stopped(f"{path.name} changed during the comparison")


def run_all(evidence: Evidence, setup: Setup, trials: Sequence[Trial], candidates: Sequence[Candidate]) -> None:
    """Finish each case with all policies and repeats before the next, so that a partial run still has pairs."""
    for number, trial in enumerate(trials, 1):
        failures = []
        for repeat in range(1, setup.repeats + 1):
            for candidate in candidates:
                key = {"case": trial[0], "policy": candidate.name, "repeat": repeat}
                record = evidence.add(key, setup, trial, candidate)
                if record["status"] == "failed" and (candidate.name, record["reason"]) not in failures:
                    failures.append((candidate.name, record["reason"]))
        say(f"{number:{len(str(len(trials)))}}/{len(trials)}  {trial[0]}")
        for name, reason in failures:
            say(f"   {name} failed: {reason}")


def parse() -> tuple[argparse.ArgumentParser, argparse.Namespace]:
    parser = argparse.ArgumentParser(description="Compare camera-only policies on the cases of a native-sim-check report.")
    parser.add_argument("simulator", help="command that starts native-sim-lockstep")
    parser.add_argument("report", type=Path, help="report.json of a native-sim-check output directory")
    parser.add_argument("policies", nargs="+", metavar="policy",
                        help="FILE.py, NAME=FILE.py or NAME=COMMAND. The others are paired with the first one")
    parser.add_argument("--output", type=Path, help="new directory for the evidence")
    parser.add_argument("--case", action="append", default=[], help="drive only this case. Repeat for several")
    parser.add_argument("--decisions", type=int, default=60)
    parser.add_argument("--steps", type=int, default=4, help="simulation steps per decision")
    parser.add_argument("--delay", type=int, default=0, help="steps before a new action takes effect")
    parser.add_argument("--repeats", type=int, default=2, help="drives of every case and policy, from 1 to 10")
    parser.add_argument("--timeout", type=float, default=30, help="wall clock seconds that a policy gets per decision")
    parser.add_argument("--max-drives", type=int, default=200, help=f"at most {MAX_DRIVES}")
    parser.add_argument("--dry-run", action="store_true", help="load policies and check first images without driving")
    args = parser.parse_args()
    if bool(args.output) == args.dry_run:
        parser.error("Choose a new --output directory or --dry-run")
    if args.output and (args.output.exists() or args.output.is_symlink()):
        parser.error("Expected a new output directory")
    if not 1 <= args.repeats <= 10 or not 1 <= args.max_drives <= MAX_DRIVES:
        parser.error(f"--repeats goes from 1 to 10 and --max-drives from 1 to {MAX_DRIVES}")
    if not (math.isfinite(args.timeout) and 0 < args.timeout <= 3600):
        parser.error("--timeout must be a positive number of at most 3600 seconds")
    return parser, args


def prepare(args: argparse.Namespace) -> tuple[Setup, list[Trial], dict[str, Any], list[Candidate]]:
    """Find everything that could stop the comparison before its first drive."""
    check_schedule(args.decisions, args.steps, args.delay)
    simulator = shlex.split(args.simulator)
    if not simulator or not simulator[-1].endswith(DRIVE):
        raise ValueError(f"Expected a command that ends with {DRIVE}")
    setup = Setup(tuple(simulator), args.decisions, args.steps, args.delay, args.repeats, args.timeout)
    if not shutil.which(setup.compare[0]):
        raise ValueError(f"Cannot find {setup.compare[0]}. Build {COMPARE} too")
    trials, check = select_cases(args.report, args.case)
    drives = check_workload(setup, len(trials), len(args.policies), args.max_drives)
    candidates = read_policies(args.policies, setup)
    say(f"{count(len(trials), 'case')} x {count(len(candidates), 'policy', 'policies')} x "
        f"{count(setup.repeats, 'repeat')}: {count(drives, 'drive')} of {count(setup.decisions, 'decision')}, "
        f"{count(setup.steps, 'step')} each")
    for trial, start in zip(trials, check["selected"], strict=True):
        check_first_image(simulator, trial, start["firstJpegFnv32"])
    return setup, trials, check, candidates


def main() -> int:
    parser, args = parse()
    try:
        setup, trials, check, candidates = prepare(args)
        if args.dry_run:
            return 0
        evidence = Evidence(args.output, setup, candidates, check)
    except (OSError, ValueError, RecursionError, PolicyError, subprocess.TimeoutExpired) as error:
        parser.error(str(error))
    except KeyboardInterrupt:
        parser.exit(2, "Interrupted before the first drive\n")
    started, problem = time.perf_counter(), ""
    # A KeyboardInterrupt during Popen can lose the process before its
    # context manager takes ownership. That child may save a tape after
    # settle() has discarded the interrupted drive. Stop at safe points
    # instead, with both children joined before touching the record.
    previous = signal.signal(signal.SIGINT, setup.interrupt.request)
    try:
        run_all(evidence, setup, trials, candidates)
    except Stopped as error:
        problem = str(error)
        evidence.settle()
    finally:
        signal.signal(signal.SIGINT, previous)
    if problem:
        say(f"{problem}. Only the finished drives are kept")
    say(f"{count(len(evidence.drives), 'drive')} in {time.perf_counter() - started:.1f} s. "
        f"Median of per-drive decision medians: {evidence.wall_times()}\n")
    status = subprocess.call([*setup.compare, str(args.output)])
    return 2 if problem else status


if __name__ == "__main__":
    raise SystemExit(main())
