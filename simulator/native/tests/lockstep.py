"""Drive the built lockstep command over real pipes with the example client."""

import json
import math
import shlex
import subprocess
import sys
import tempfile
from contextlib import suppress
from io import BytesIO
from pathlib import Path

NATIVE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(NATIVE / "tools"))
from lockstep import Action, Lockstep, LockstepError, drive, launch, seek_floor, variation

SMALL = ("--width", "160", "--height", "120")
POLICY = f"""
import sys
sys.path.insert(0, {str(NATIVE / "tools")!r})
from lockstep import Lockstep, seek_floor
sim = Lockstep(sys.stdout.buffer, sys.stdin.buffer)
for _ in range(12):
    sim.act(seek_floor(sim.observe()), 3)
"""


def development_room():
    """A room that no other test or example uses, at an unusual 50 Hz."""

    def box(name, x, z, width, depth, height, boundary=False):
        return {"id": name, "x": x, "z": z, "width": width, "depth": depth, "height": height,
                "rotationRadians": 0, "boundary": boundary}

    return {
        "scenarioId": "lockstep-development-room",
        "map": {
            "columns": 5, "rows": 6,
            "obstacles": [
                box("north", 0, -3, 5.2, 0.2, 2, True), box("south", 0, 3, 5.2, 0.2, 2, True),
                box("west", -2.5, 0, 0.2, 6.2, 2, True), box("east", 2.5, 0, 0.2, 6.2, 2, True),
                box("crate", 0.2, 0.3, 0.9, 0.5, 0.6),
            ],
            "instances": [{"id": "carton", "asset": "printed-carton", "x": -1.2, "z": 0.9, "rotationRadians": 0.4}],
        },
        "spawn": {"x": 0, "z": 2.2, "headingRadians": -math.pi / 2},
        "vehicle": {"speedUnitsPerFrame": 0.03, "wheelbase": 0.46, "radius": 0.26, "maxSteeringAngleRadians": 0.64},
        "camera": {"height": 0.17, "pitchDownRadians": 0.06, "verticalFovDegrees": 66, "near": 0.04, "far": 12,
                   "barrelDistortion": 0.1, "vignette": 0.1},
        "materials": {"floor": [176, 170, 158], "obstacle": [60, 110, 170], "wall": [230, 226, 214], "seed": 3,
                      "textureScale": 1},
        "fps": 50,
    }


def check_loop(command, work):
    """Repeat bounded camera-driven drives over several maps, seeds and cameras."""
    room = work / "room.json"
    room.write_text(json.dumps(development_room()))
    shipped = NATIVE / "maps/showcase.json"
    trials = ((room, 0, "standard", 0), (room, 1, "standard", 0), (room, 1, "picar", 0), (room, 1, "picar", 2),
              (shipped, 2, "picar", 1))
    digests = set()
    for trial, (scene, seed, rendering, delay) in enumerate(trials):
        document = json.loads(scene.read_text())
        runs = []
        for repeat in range(2):
            tape = work / f"loop-{trial}-{repeat}.json"
            options = ("--patch", json.dumps(variation(document, seed)), "--camera-rendering", rendering, *SMALL)
            with launch(command, scene, *options, "--tape", str(tape)) as sim:
                assert (sim.width, sim.height, sim.step_seconds) == (160, 120, 1 / document["fps"])
                digest = drive(sim, seek_floor, 10, 5, delay)
                last = sim.observe()
            assert last.frame_index == 50 and last.milliseconds == round(50_000 / document["fps"])
            assert math.isclose(last.seconds, 50 / document["fps"], abs_tol=1e-9)
            runs.append((digest, last, tape.read_bytes()))
        assert runs[0] == runs[1], "The same inputs gave another drive"
        saved = json.loads(runs[0][2])
        capture = saved["lockstep"]
        assert capture["frames"] == list(range(0, 51, 5))
        assert capture["rendering"] == rendering and capture["format"] == "rgb8"
        outcome = saved["evaluator"]
        assert outcome["simulationTimeSeconds"] == last.seconds and outcome["pathLength"] > 0.2
        digests.add(runs[0][0])
    assert len(digests) == len(trials), "A map, seed, rendering or delay had no effect"
    return room


def check_steps(command, room):
    """One long action equals the same controls in short ones, seen on the way."""
    turn = Action("forward", 0.5, 0.8)
    with launch(command, room, *SMALL) as whole, launch(command, room, *SMALL) as parts:
        start = whole.observe()
        assert start == whole.observe() == parts.observe(), "Observing advanced the drive"
        assert len(start.rgb) == 160 * 120 * 3
        whole.act(turn, 6)
        views = []
        for _ in range(6):
            parts.act(turn, 1)
            views.append(parts.observe())
        assert [view.frame_index for view in views] == [1, 2, 3, 4, 5, 6]
        assert [view.milliseconds for view in views] == [20, 40, 60, 80, 100, 120]
        assert whole.observe() == views[-1] and len({view.rgb for view in views}) == 6
        whole.act(Action(), 1)
        parts.act(Action("reverse", 0, 1), 1)
        assert whole.observe().rgb != parts.observe().rgb, "The action did not reach the camera"


def check_separate_policy(command, room, work):
    """A policy in another process gets the two pipes and nothing else."""
    tape = work / "separate.json"
    with subprocess.Popen([*command, room, *SMALL, "--tape", tape], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE) as simulator:
        policy = subprocess.Popen([sys.executable, "-I", "-S", "-B", "-c", POLICY], stdin=simulator.stdout,
                                  stdout=simulator.stdin)
        simulator.stdin.close()
        simulator.stdout.close()
        assert policy.wait(timeout=20) == 0 and simulator.wait(timeout=20) == 0
    assert json.loads(tape.read_text())["steps"] == 36


def check_endings(command, room, work):
    """Each way a session can end, with its exit status, tape and diagnostics."""
    act = b'{"type":"act","frameIndex":0,"steps":3,"motion":"forward","steering":0,"throttle":1}\n'

    def finish(requests, *options, scene=room):
        tape = work / f"end-{len(list(work.iterdir()))}.json"
        done = subprocess.run([*command, scene, "--width", "80", "--height", "60", "--tape", tape, *options],
                              input=requests, capture_output=True, timeout=20, check=False)
        steps = json.loads(tape.read_text())["steps"] if tape.exists() else None
        return done.returncode, done.stdout, done.stderr.decode(), steps

    status, output, diagnostics, steps = finish(b"")
    assert (status, output.count(b"\n"), diagnostics, steps) == (0, 1, "", 0)
    assert finish(act + b'{"type":"close"}\n')[0::3] == (0, 3)
    status, output, diagnostics, steps = finish(act + act + b"nonsense\n")
    kinds = [json.loads(line).get("code", "") for line in output.splitlines()]
    assert (status, kinds, diagnostics, steps) == (0, ["", "", "stale_frame", "invalid_request"], "", 3)
    status, output, diagnostics, steps = finish(act + b'{"type":"close"}')
    assert status == 1 and steps == 3 and b"closed" not in output and "inside a request" in diagnostics
    status, output, _, steps = finish(act * 2, "--max-steps", "2")
    assert (status, steps) == (0, 0) and b"step_limit" in output

    # Problems before the drive leave the stream empty and explain themselves.
    missing = work / "missing.json"
    unknown = development_room()
    unknown["map"]["instances"][0]["asset"] = "no-such-object"
    missing.write_text(json.dumps(unknown))
    for options, scene, reason in (((), missing, "Unknown asset: no-such-object"),
                                   (("--patch", '{"fps":null}'), room, "null"),
                                   (("--patch", '{"fps":50,"fps":60}'), room, "Duplicate"),
                                   (("--patch", '{"spawn":{"x":0.2,"z":0.3}}'), room, "intersects obstacle crate"),
                                   (("--quality", "2"), room, "quality"), (("--width", "90"), room, "Duplicate option"),
                                   (("--verbose", "1"), room, "Unknown option")):
        status, output, diagnostics, steps = finish(act, *options, scene=scene)
        assert (status, output, steps) == (1, b"", None) and reason in diagnostics, diagnostics

    # A driver that disappears with an image on the way still leaves a tape.
    tape = work / "abandoned.json"
    simulator = subprocess.Popen([*command, room, "--tape", tape], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.PIPE)
    simulator.stdin.write(act + b'{"type":"observe"}\n' * 3)
    simulator.stdout.readline()
    simulator.stdout.close()
    assert b"stopped reading" in simulator.communicate(timeout=20)[1] and simulator.returncode == 1
    assert json.loads(tape.read_text())["steps"] == 3

    before = tape.read_bytes()
    try:
        with launch(command, room, "--tape", str(tape)):
            raise AssertionError("An existing tape was accepted")
    except LockstepError as error:
        assert "new tape file" in str(error) and tape.read_bytes() == before

    # Parallel experiments must never replace another drive's tape, even
    # when the other writer finishes after this process announced readiness.
    late = work / "occupied.json"
    try:
        with launch(command, room, "--tape", str(late)) as sim:
            sim.act(Action(), 1)
            late.write_bytes(before)
    except LockstepError:
        assert late.read_bytes() == before
    else:
        raise AssertionError("Replaced a tape created during a drive")


def check_alignment():
    """Do not pass a mistimed or incorrectly framed image to the policy."""
    ready = {"type": "ready", "version": 1, "format": "rgb8", "width": 80, "height": 60, "stepSeconds": 0.02}
    image = {"type": "observation", "frameIndex": 0, "simulationTimeSeconds": 0, "simulationTimeMs": 0, "bytes": 14400}
    for change in ({"frameIndex": 1}, {"simulationTimeSeconds": 0.01}, {"simulationTimeMs": 1}, {"bytes": 0}):
        replies = (json.dumps(ready) + "\n" + json.dumps(image | change) + "\n").encode() + bytes(14400)
        client = Lockstep(BytesIO(), BytesIO(replies))
        try:
            client.observe()
        except LockstepError:
            continue
        raise AssertionError(f"Accepted {change}")


def check_example(command, room):
    example = [sys.executable, "-I", "-S", "-B", NATIVE / "tools/lockstep.py", shlex.join(command), room]
    for invalid in (("--seeds", "0"), ("--decisions", "-1"), ("--steps", "601"), ("--delay", "4"),
                    ("--decisions", "216001")):
        result = subprocess.run([*example, *invalid], capture_output=True, timeout=10, check=False)
        assert result.returncode == 2 and not result.stdout, invalid
    result = subprocess.run([*example, "--seeds", "1", "--decisions", "2", "--delay", "1"],
                            capture_output=True, timeout=10, check=True)
    assert result.stdout.count(b"identical") == 1


class Interrupted(Exception):
    """Stands for Ctrl+C or an error inside the policy."""


def check_client_failures(command, room, work):
    """The client reports the real cause and never blames the map for it."""
    forward = Action("forward", 0, 1)

    def failure(body, *options):
        tape = work / f"failure-{len(list(work.iterdir()))}.json"
        try:
            with launch(command, room, *SMALL, "--tape", str(tape), *options) as sim:
                body(sim)
        except (LockstepError, Interrupted) as error:
            return type(error), str(error), json.loads(tape.read_text())["steps"]
        raise AssertionError("Expected a failure")

    def interrupted(sim):
        sim.act(forward, 2)
        sim._requests.write(b"{")  # the simulator fails as well, as it does on Ctrl+C
        raise Interrupted("stop")

    def too_late(sim):
        with suppress(LockstepError):
            sim.act(forward, 3)
        assert sim._replies.read() == b""  # wait until the simulator is gone
        sim.act(forward, 1)

    assert failure(interrupted) == (Interrupted, "stop", 2)
    assert failure(lambda sim: sim.act(forward, 3), "--max-steps", "2") == (LockstepError, "step_limit", 0)
    assert failure(too_late, "--max-steps", "2") == (LockstepError, "The simulator stopped", 0)
    assert failure(lambda sim: sim.act(Action("forward", 2, 1), 1)) == (
        LockstepError, "Invalid numeric field: steering", 0)


def main(*command):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        room = check_loop(command, work)
        check_steps(command, room)
        check_separate_policy(command, room, work)
        check_endings(command, room, work)
        check_client_failures(command, room, work)
        check_alignment()
        check_example(command, room)
    print("Camera-driven drives, step alignment, a separate policy and every ending agree")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("The lockstep test requires enabled assertions")
    main(str(Path(sys.argv[1]).resolve(strict=True)), *sys.argv[2:])
