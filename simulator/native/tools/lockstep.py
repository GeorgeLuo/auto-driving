"""Drive the native simulator one decision at a time with the standard library.

`launch` starts a simulator process for one drive and `Lockstep` talks to it.
Run this file to preflight maps, vary them by seed and repeat each
camera-driven drive, or to drive the cases of a native-sim-check report.
See docs/lockstep.md for the format and its timing.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
import random
import re
import shlex
import subprocess
import tempfile
from collections.abc import Callable, Iterator, Sequence
from contextlib import contextmanager, suppress
from dataclasses import dataclass
from pathlib import Path
from typing import Any, BinaryIO


class LockstepError(RuntimeError):
    """The simulator refused a request, ended the drive or could not run it."""


@dataclass(frozen=True)
class Observation:
    """One front camera image and the simulated time of its exposure."""

    frame_index: int
    seconds: float
    milliseconds: int
    width: int
    height: int
    rgb: bytes  # R, G, B for each pixel, left to right from the top row, no padding


@dataclass(frozen=True)
class Action:
    motion: str = "none"  # forward, reverse or none
    steering: float = 0.0  # from -1 (right) to 1 (left)
    throttle: float = 0.0  # from 0 to 1


Policy = Callable[[Observation], Action]
Trial = tuple[str, Path, list[str]]  # name, map file and options of the simulator


class Lockstep:
    """Client for one drive. The simulator waits for every request."""

    def __init__(self, requests: BinaryIO, replies: BinaryIO) -> None:
        self._requests, self._replies = requests, replies
        ready = self._receive("ready")
        if ready["version"] != 1 or ready["format"] != "rgb8":
            raise LockstepError("This client reads version 1 with rgb8 images")
        self.width: int = ready["width"]
        self.height: int = ready["height"]
        self.step_seconds: float = ready["stepSeconds"]
        self._frame_index = 0

    def observe(self) -> Observation:
        """Expose the camera now. Time stands still until the next action."""
        reply = self._ask({"type": "observe"}, "observation")
        size = self.width * self.height * 3
        if reply["bytes"] != size:
            raise LockstepError("Unexpected RGB image size")
        rgb = self._replies.read(size)
        if len(rgb) != size:
            raise LockstepError("The image ended early")
        return Observation(reply["frameIndex"], reply["simulationTimeSeconds"], reply["simulationTimeMs"],
                           self.width, self.height, rgb)

    def act(self, action: Action, steps: int) -> None:
        """Hold one action for exactly this many simulation steps."""
        reply = self._ask({"type": "act", "frameIndex": self._frame_index, "steps": steps, "motion": action.motion,
                           "steering": action.steering, "throttle": action.throttle}, "action")
        self._frame_index = reply["frameIndex"]

    def _ask(self, request: dict[str, Any], expected: str) -> dict[str, Any]:
        try:
            self._requests.write(json.dumps(request).encode() + b"\n")
            self._requests.flush()
        except BrokenPipeError:
            raise LockstepError("The simulator stopped") from None
        reply = self._receive(expected)
        frame = self._frame_index + request.get("steps", 0)
        seconds = reply["simulationTimeSeconds"]
        if (reply["frameIndex"] != frame
                or not math.isclose(seconds, frame * self.step_seconds, rel_tol=1e-9)
                or abs(reply["simulationTimeMs"] - seconds * 1000) > 0.500001):
            raise LockstepError("Unexpected simulation stamp")
        return reply

    def _receive(self, expected: str) -> dict[str, Any]:
        line = self._replies.readline()
        if not line.endswith(b"\n"):
            raise LockstepError("The simulator stopped")
        reply = json.loads(line)
        if reply["type"] != expected:
            raise LockstepError(reply.get("message") or reply.get("reason"))
        return reply


@contextmanager
def launch(command: Sequence[str], scene: Path, *options: str) -> Iterator[Lockstep]:
    """Run one drive in a new process. Its tape is complete when the block ends.

    If the simulator fails, `LockstepError` gives its own explanation. Any other
    exception, such as one from the policy or Ctrl+C, passes through unchanged.
    """
    problem = None
    with tempfile.TemporaryFile() as diagnostics:
        process = subprocess.Popen([*command, str(scene), *options], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=diagnostics)
        assert process.stdin and process.stdout
        try:
            yield Lockstep(process.stdin, process.stdout)
        except LockstepError as error:
            problem = error
        finally:
            # Closing the input between requests ends the drive normally.
            with suppress(BrokenPipeError):
                process.stdin.close()
            process.stdout.close()
            status = process.wait(timeout=30)
        if status:
            diagnostics.seek(0)
            problem = LockstepError(diagnostics.read().decode().strip() or f"Exit status {status}")
    if problem:
        raise problem


def seek_floor(view: Observation) -> Action:
    """Steer to the side that looks more like the floor in front of the car.

    This small example uses nothing but pixels. It can still hit obstacles.
    """

    def pixels(left: float, right: float, top: float, bottom: float) -> list[bytes]:
        columns = range(int(left * view.width), int(right * view.width), 2)
        rows = range(int(top * view.height), int(bottom * view.height), 2)
        starts = (3 * (y * view.width + x) for y in rows for x in columns)
        return [view.rgb[i:i + 3] for i in starts]

    patch = pixels(0.4, 0.6, 0.85, 1)
    floor = [sum(channel) / len(patch) for channel in zip(*patch, strict=True)]

    def unlike_floor(side: list[bytes]) -> float:
        return sum(abs(a - b) for pixel in side for a, b in zip(pixel, floor, strict=True)) / len(side)

    left = unlike_floor(pixels(0, 0.5, 0.4, 0.8))
    right = unlike_floor(pixels(0.5, 1, 0.4, 0.8))
    steering = 3 * (right - left) / (right + left + 1)
    return Action("forward", max(-1.0, min(1.0, steering)), 0.6)


def variation(scene: dict[str, Any], seed: int) -> dict[str, Any]:
    """Draw small changes of texture, light, mounting, placement and motor delay.

    Seed 0 keeps the scene as authored. A seed gives the same patch every time.
    Only PiCar rendering responds to the light level.
    """
    if seed == 0:
        return {}
    draw = random.Random(seed).uniform
    return {
        "materials": {"seed": seed},
        "map": {"light": {"lux": round(draw(40, 400))}},
        "camera": {"pitchDownRadians": scene["camera"]["pitchDownRadians"] + draw(-0.03, 0.03)},
        "spawn": {"headingRadians": scene["spawn"]["headingRadians"] + draw(-0.1, 0.1)},
        "fidelity": {"startupLagMs": round(draw(0, 120))},
    }


def fnv32(*chunks: bytes) -> int:
    """FNV-1a over all chunks in order, as in the native reports. It detects accidental changes only."""
    value = 2166136261
    for chunk in chunks:
        for byte in chunk:
            value = (value ^ byte) * 16777619 & 0xFFFFFFFF
    return value


def _checked_trial(case: dict[str, Any], directory: Path) -> Trial:
    """Bind a saved map to its camera, without accepting arbitrary launch options."""
    name, camera = case["id"], case["image"]
    relative = f"maps/{name}.json"
    if not re.fullmatch(r"[A-Za-z0-9_][A-Za-z0-9_.,+=-]{0,199}", name) or case["mapFile"] != relative:
        raise ValueError("Invalid case name or map path")
    scene = directory / relative
    if scene.parent.is_symlink() or scene.is_symlink() or not scene.is_file():
        raise ValueError(f"Missing or linked map for {name}")
    # Preserve the exact decimal spelling of quality from the simulator.
    quality = case["lockstep"][6]
    rendering = camera["rendering"]
    options = ["--width", str(camera["width"]), "--height", str(camera["height"]),
               "--quality", quality, "--camera-rendering", rendering]
    valid_quality = isinstance(quality, str) and float(quality) == camera["quality"] and 0.4 <= camera["quality"] <= 0.9
    valid_mode = rendering in ("standard", "picar-v1") or (rendering == "picar" and camera["surfaceVersion"] == 2)
    if case["lockstep"] != [relative, *options] or not valid_quality or not valid_mode:
        raise ValueError(f"Unexpected camera options for {name}")
    # The map as saved, then the compact JSON array of camera arguments.
    if fnv32(scene.read_bytes(), json.dumps(options, separators=(",", ":")).encode()) != case["settingsFnv32"]:
        raise ValueError(f"The map or camera settings for {name} changed. Check it again")
    return name, scene, options


def checked_cases(report: Path, *, data: bytes | None = None) -> list[Trial]:
    """Validate all the usable cases before starting even the first drive."""
    document = json.loads(report.read_bytes() if data is None else data)
    try:
        if (document["schemaVersion"] != 1 or document["kind"] != "check"
                or document["classification"] != "non-sensor" or not isinstance(document["cases"], list)):
            raise ValueError("Expected a version 1 native-sim-check report")
        trials = []
        seen = set()
        for case in document["cases"]:
            if case["id"].lower() in seen or case["status"] not in ("ok", "warning", "error"):
                raise ValueError("Duplicate case or unknown status in check report")
            seen.add(case["id"].lower())
            if case["status"] != "error":
                trials.append(_checked_trial(case, report.parent))
        return trials
    except (KeyError, IndexError, TypeError, AttributeError) as error:
        raise ValueError("Incomplete native-sim-check report") from error


def check_schedule(decisions: int, steps: int, delay: int) -> None:
    """Reject invalid runs before sending even the initial delayed action."""
    if decisions < 1:
        raise ValueError("Expected at least one decision")
    if not 0 <= delay < steps:
        raise ValueError("Expected a nonnegative delay shorter than the decision interval")
    if max(delay, steps - delay) > 600:
        raise ValueError("Each action can hold for at most 600 steps")
    if decisions * steps > 216_000:
        raise ValueError("A drive can have at most 216000 steps")


def drive(sim: Lockstep, policy: Policy, decisions: int, steps: int, delay: int = 0) -> str:
    """Run one bounded loop and return a digest of every image, time and action.

    For the first `delay` steps of each decision the previous action stays in
    force, as it would on a car that is still working on its latest image.
    """
    check_schedule(decisions, steps, delay)
    digest = hashlib.sha256()
    previous = Action()
    for _ in range(decisions):
        view = sim.observe()
        action = policy(view)
        if delay:
            sim.act(previous, delay)
        sim.act(action, steps - delay)
        previous = action
        digest.update(repr((view.frame_index, view.seconds, view.milliseconds, action, steps, delay)).encode())
        digest.update(view.rgb)
    return digest.hexdigest()


def preflight(command: Sequence[str], maps: Sequence[Path], seeds: int, camera: Sequence[str]) -> list[Trial]:
    """Load every variation and take its first image before spending time on a drive."""
    trials: list[Trial] = []
    unusable = 0
    for scene in maps:
        for seed in range(seeds):
            # The original map comes first, so the simulator gets to explain what is wrong with it.
            patch = variation(json.loads(scene.read_text()), seed) if seed else {}
            options = ["--patch", json.dumps(patch), *camera]
            try:
                with launch(command, scene, *options) as sim:
                    sim.observe()
            except (LockstepError, OSError) as error:
                unusable += 1
                print(f"{scene.stem} seed {seed}: {error}")
                break
            trials.append((f"{scene.stem} seed {seed}", scene, options))
    return [] if unusable else trials


def compare(command: Sequence[str], trials: Sequence[Trial], decisions: int, steps: int, delay: int) -> int:
    """Drive every trial twice, print the results and count the trials that did not repeat."""

    def run(scene: Path, options: list[str]) -> tuple[str, dict[str, Any]]:
        with tempfile.TemporaryDirectory() as work:
            tape = Path(work) / "tape.json"
            with launch(command, scene, *options, "--tape", str(tape)) as sim:
                digest = drive(sim, seek_floor, decisions, steps, delay)
            # Read evaluator results only after the policy has finished.
            return digest, json.loads(tape.read_text())["evaluator"]

    wide = max(len(name) for name, _, _ in trials)
    print(f"{'case':{wide}}  seconds   path  contact steps  repeat     images and actions")
    different = 0
    for name, scene, options in trials:
        (digest, result), (again, other) = run(scene, options), run(scene, options)
        same = digest == again and result == other
        different += not same
        print(f"{name:{wide}} {result['simulationTimeSeconds']:8.2f} {result['pathLength']:6.2f} "
              f"{result['contactLimitedSteps']:14}  {'identical' if same else 'DIFFERENT'}  {digest[:16]}")
    return different


def main() -> int:
    parser = argparse.ArgumentParser(description="Preflight, vary and repeat camera-driven drives.")
    parser.add_argument("simulator", help="command that starts native-sim-lockstep")
    parser.add_argument("maps", nargs="*", type=Path)
    parser.add_argument("--checked", type=Path, metavar="REPORT",
                        help="drive the usable cases of this native-sim-check report instead")
    parser.add_argument("--seeds", type=int, help="variations of each map, starting with the original (default 3)")
    parser.add_argument("--decisions", type=int, default=60)
    parser.add_argument("--steps", type=int, default=4, help="simulation steps per decision")
    parser.add_argument("--delay", type=int, default=0, help="steps before a new action takes effect")
    parser.add_argument("--camera-rendering", choices=["standard", "picar", "picar-v1"])
    args = parser.parse_args()
    if bool(args.checked) == bool(args.maps):
        parser.error("Name either maps or a --checked report")
    if args.checked and (args.seeds is not None or args.camera_rendering):
        parser.error("A --checked report already has the variations and cameras")
    seeds = 3 if args.seeds is None else args.seeds
    if seeds < 1:
        parser.error("--seeds must include at least the original map")
    try:
        check_schedule(args.decisions, args.steps, args.delay)
        command = shlex.split(args.simulator)
        checked = checked_cases(args.checked) if args.checked else []
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if not command:
        parser.error("Expected a simulator command")
    if args.checked and not checked:
        parser.error("The report has no usable case")
    camera = ["--width", "160", "--height", "120", "--camera-rendering", args.camera_rendering or "standard"]
    trials = checked or preflight(command, args.maps, seeds, camera)
    return 0 if trials and not compare(command, trials, args.decisions, args.steps, args.delay) else 1


if __name__ == "__main__":
    raise SystemExit(main())
