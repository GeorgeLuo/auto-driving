"""Compare real policy processes over pipes, then repeat, replay and spoil their evidence."""

import json
import math
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from unittest.mock import patch

NATIVE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(NATIVE / "tools"))
import compare as runner
from lockstep import Action, drive, launch

# Look at the lower half of the picture. The crate is much darker than the floor.
LOOK = """
from lockstep import Action
def sides(view):
    row, half = view.width * 3, view.width // 2 * 3
    lower = [view.rgb[i:i + row] for i in range(len(view.rgb) // 2, len(view.rgb), row)]
    return sum(sum(line[:half]) for line in lower), sum(sum(line[half:]) for line in lower)
"""
POLICIES = {
    "straight": "from lockstep import Action\ndef policy(view): return Action('forward', 0, 0.6)\n",
    "away": LOOK + """
def policy(view):
    left, right = sides(view)
    return Action("forward", 0.8 if left > right else -0.8, 0.6)
""",
    # Its state must be new in every drive. What it prints must not disturb the protocol.
    "steady": """
from lockstep import Action
class Steady:
    def __init__(self): self.count = 0
    def __call__(self, view):
        self.count += 1
        print("decision", self.count, flush=True)
        return Action("forward", 0.1 * self.count, 0.5)
policy = Steady()
""",
    "fragile": LOOK + """
def policy(view):
    left, right = sides(view)
    if view.frame_index >= 8 and left < right: raise LookupError("lost on the left")
    return Action("forward", 0, 0.6)
""",
    "dice": """
from pathlib import Path
from lockstep import Action
def policy(view):
    # A stateful file makes every second drive different, without a probabilistic assertion.
    marker = Path("toggle")
    if view.frame_index == 0:
        if marker.exists(): marker.unlink()
        else: marker.touch()
    return Action("forward", 0.5 if marker.exists() else -0.5, 0.6)
""",
    "stuck": """
import time
from lockstep import Action
def policy(view):
    if view.frame_index: time.sleep(60)
    return Action("reverse", 0, 0.5)
""",
    "wild": "from lockstep import Action\ndef policy(view): return Action('forward', 1.5, 0.5)\n",
    "forgetful": "def policy(view): view.frame_index\n",
    "spy": """
import sys
from pathlib import Path
from lockstep import Action
assert [Path(arg).name for arg in sys.argv] == ["policy_host.py", "spy.py"]
def policy(view):
    assert set(vars(view)) == {"frame_index", "seconds", "milliseconds", "width", "height", "rgb"}
    assert sys.stdin.read() == ""
    print("camera only")
    return Action()
""",
    "editor": """
from pathlib import Path
from lockstep import Action
def policy(view):
    Path(__file__).write_text(Path(__file__).read_text() + "# a new version")
    return Action()
""",
}
# The same protocol without the host, as a program in any language would speak it.
PROGRAM = """
import json, sys
while line := sys.stdin.buffer.readline():
    header = json.loads(line)
    assert set(header) == {"type", "frameIndex", "bytes", "width", "height", "simulationTimeSeconds", "simulationTimeMs"}
    assert header["type"] == "observation"
    assert len(sys.stdin.buffer.read(header["bytes"])) == header["width"] * header["height"] * 3
    print('{"steering":0,"throttle":0.6,"motion":"forward"}', flush=True)
"""


def crate(x):
    return [{"id": "crate", "x": x, "z": 0.9, "width": 1.0, "depth": 0.5, "height": 0.9, "rotationRadians": 0,
             "boundary": False}]


def starts(tool, work):
    """Check a room with a crate on either side, in two lights, and a room without space for the car."""
    room = {
        "scenarioId": "compare-development-room",
        "map": {"columns": 6, "rows": 7, "obstacles": []},
        "spawn": {"x": 0, "z": 2.3, "headingRadians": -math.pi / 2},
        "vehicle": {"speedUnitsPerFrame": 0.05, "wheelbase": 0.46, "radius": 0.26, "maxSteeringAngleRadians": 0.6},
        "camera": {"height": 0.2, "pitchDownRadians": 0.15, "verticalFovDegrees": 66, "near": 0.03, "far": 14,
                   "barrelDistortion": 0, "vignette": 0},
        "materials": {"floor": [196, 190, 176], "obstacle": [38, 34, 44], "wall": [208, 206, 198], "seed": 7,
                      "textureScale": 1},
        "fps": 40,
    }
    (work / "room.json").write_text(json.dumps(room))
    (work / "narrow.json").write_text(json.dumps(room | {"spawn": room["spawn"] | {"z": 3.45}}))
    plan = {"version": 1, "common": {"image": {"width": 80, "height": 60}}, "factors": {
        "crate": {side: {"patch": {"map": {"obstacles": crate(x)}}} for side, x in (("left", -0.55), ("right", 0.55))},
        "light": {"day": {}, "dusk": {"patch": {"map": {"light": {"lux": 40}}}}}}}
    (work / "plan.json").write_text(json.dumps(plan))
    done = subprocess.run([*tool("check"), work / "room.json", work / "narrow.json", "--plan", work / "plan.json",
                           "--output", work / "checks"], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 1 and "4 with errors" in done.stdout, done
    for name, text in POLICIES.items():
        (work / f"{name}.py").write_text(text)
    (work / "raw-policy").write_text(PROGRAM)
    return work / "checks/report.json"


class Runner:
    def __init__(self, tool, report, work):
        # As isolated as -I, except that the tool finds the files beside it.
        self.start = [sys.executable, "-E", "-s", "-S", "-B", NATIVE / "tools/compare.py", shlex.join(tool("lockstep"))]
        self.report, self.work = report, work

    def command(self, *policies, output=None, report=None, options=()):
        end = ("--output", self.work / output) if output else ("--dry-run",)
        return [*self.start, report or self.report, *policies, "--decisions", "10", *options, *end]

    def __call__(self, *policies, status=0, **settings):
        done = subprocess.run(self.command(*policies, **settings), cwd=self.work, capture_output=True, text=True,
                              timeout=60, check=False)
        assert done.returncode == status, (done.returncode, done.stdout, done.stderr)
        return done


def files(directory):
    return {path.relative_to(directory).as_posix(): path.read_bytes() for path in directory.rglob("*")
            if path.is_file() and path.name != "timing.json"}


def check_comparison(tool, run, work):
    """Three policies from four starts, their pairs, their repeats and an exact replay of every drive."""
    done = run("straight.py", "away.py", "steady.py", output="first")
    saved = files(work / "first")
    report = json.loads(saved["report.json"])
    assert "4 cases x 3 policies x 2 repeats: 24 drives of 10 decisions, 4 steps each" in done.stdout, done.stdout
    assert "24 drives, none failed. All repeats are identical" in done.stdout and "4 cases of the check" in done.stdout
    assert report["complete"] and report["drives"] == {"planned": 24, "kept": 24, "failed": 0, "invalidEvidence": 0,
                                                       "differentRepeats": 0}
    cases = {case["id"]: case for case in report["cases"]}
    assert len(cases) == 4 and len(report["check"]["unusable"]) == 4
    # Every policy drives once before any drives again, so that an early end leaves pairs.
    order = [(entry["policy"], entry["repeat"]) for entry in json.loads(saved["runs.json"])["runs"][:6]]
    assert order == [(name, repeat) for repeat in (1, 2) for name in ("straight", "away", "steady")]
    # Light does not reach the standard camera, so every drive repeats in the other light.
    assert report["equalDrives"] == [[f"room,crate={side},light={light}" for light in ("day", "dusk")]
                                     for side in ("left", "right")]

    def first_turn(side):
        tape = json.loads(saved[f"tapes/room,crate={side},light=day/away-1.json"])
        return tape["runs"][0][2]

    assert first_turn("left") < 0 < first_turn("right"), "The camera must decide which way to turn"
    left, right = (cases[f"room,crate={side},light=day"] for side in ("left", "right"))
    assert left["firstImageSha256"] != right["firstImageSha256"]
    assert all(pair["firstDifferenceSeconds"] == 0 and pair["separation"]["max"] > 0.1
               for pair in left["pairedWithBaseline"].values())

    for name in (name for name in saved if name.startswith("tapes/")):
        replay = subprocess.run([*tool("replay"), work / "first" / name], capture_output=True, timeout=20, check=True)
        assert json.loads(replay.stdout)["verified"], name
    again = subprocess.run([*tool("compare"), work / "first"], capture_output=True, text=True, timeout=20, check=True)
    assert "agrees with" in again.stdout and files(work / "first") == saved
    assert b"decision 10" in saved["logs/room,crate=left,light=day/steady-2.txt"]
    return saved


def check_retained_images(tool, work, saved):
    """The commands on a tape bring back every image that the policy saw."""
    runs = {(entry["case"], entry["policy"], entry["repeat"]): entry for entry in json.loads(saved["runs.json"])["runs"]}
    record = runs["room,crate=right,light=dusk", "away", 2]
    commands = [Action({-1: "reverse", 0: "none", 1: "forward"}[way], steering, throttle)
                for steps, way, steering, throttle in json.loads(saved[record["tape"]])["runs"] for _ in range(steps)]
    case = next(case for case in json.loads((work / "checks/report.json").read_text())["cases"] if case["id"] == record["case"])
    scene, *options = case["lockstep"]
    with launch(tool("lockstep"), work / "checks" / scene, *options) as sim:
        assert drive(sim, lambda view: commands[view.frame_index], 10, 4) == record["digest"]


def check_reruns(run, work, saved):
    """The same comparison gives the same files. A program without the host drives in the same way."""
    one = ("--case", "room,crate=left,light=day", "--repeats", "1")
    program = f"straight={shlex.join([sys.executable, '-I', '-S', '-B', str(work / 'raw-policy')])}"
    for name in ("again", "and-again"):
        run(program, "away.py", output=name, options=one)
    again = files(work / "again")
    assert again == files(work / "and-again") and len(again) == 5, "The same comparison gave other files"
    for name in ("straight-1", "away-1"):
        tape = f"tapes/room,crate=left,light=day/{name}.json"
        assert again[tape] == saved[tape], "The drive depends on the other cases"
    run("straight.py", output="late", options=(*one, "--delay", "3"))
    late = json.loads((work / "late/tapes/room,crate=left,light=day/straight-1.json").read_text())
    assert late["runs"] == [[3, 0, 0, 0], [37, 1, 0, 0.6]], "The first action must take effect three steps late"


def check_privacy(run, work):
    """A policy learns nothing about its case, its rival or the evidence."""
    run("straight.py", "undercover=spy.py", output="blind",
        options=("--repeats", "1", "--decisions", "2", "--case", "room,crate=right,light=dusk"))
    logs = [data for name, data in files(work / "blind").items() if name.startswith("logs/")]
    assert logs == [b"camera only\ncamera only\n"]


def check_failures(run, work, saved):
    """A bad policy loses its own drives. The report says where, when and why, and the others go on."""
    both = ("--case", "room,crate=left,light=day", "--case", "room,crate=right,light=day")
    text = run("straight.py", "fragile.py", "dice.py", status=1, output="failures", options=both).stdout
    assert "FAILED at 0.20 s in 1 of 2 cases (crate=left): LookupError: lost on the left" in text, text
    assert "12 drives, 2 failed. Repeats differ for 2 of 6 starts and policies" in text and "NOT REPEATABLE" in text, text
    now = files(work / "failures")
    same = [name for name in now if "/straight-" in name]
    assert len(same) == 4 and all(now[name] == saved[name] for name in same), "A bad neighbour changed a drive"
    report = json.loads(now["report.json"])
    case = next(case for case in report["cases"] if case["id"] == "room,crate=left,light=day")
    failed = case["drives"]["fragile"][0]
    assert (failed["status"], failed["stage"], failed["steps"], failed["evidence"]) == ("failed", "policy", 8, "verified")
    assert b"Traceback" in now[failed["log"]] and case["repeats"]["dice"]["cause"] == "policy"
    assert all(pair is None for pair in case["pairedWithBaseline"].values())
    assert report["outcomes"]["dice"]["notRepeatable"] == report["contactWithBaseline"]["dice"]["notComparable"] == 2

    one = ("--case", "room,crate=right,light=day", "--repeats", "1", "--timeout", "3")
    text = run("straight.py", "stuck.py", "wild.py", "forgetful.py", status=1, output="stuck", options=one).stdout
    assert "No action within 3 s" in text and "steering must be a number from -1 to 1, not 1.5" in text, text
    assert "TypeError: policy must return an Action, not NoneType" in text, text


def check_protocol(run, work):
    """A clean last action does not excuse an extra reply or an unsuccessful exit."""
    start = ("--case", "room,crate=left,light=day", "--repeats", "1", "--decisions", "1")
    commands = []
    for name, program in (
            ("late_error", PROGRAM + "\nif 'header' in globals(): raise SystemExit(3)"),
            ("extra", PROGRAM + "\nif 'header' in globals(): print('{}')"),
            ("duplicate", PROGRAM.replace('"motion"', '"motion":"reverse","motion"')),
            ("loud", PROGRAM.replace("    header =", '    print(70000 * "!", file=sys.stderr)\n    header ='))):
        path = work / name
        path.write_text(program)
        commands.append(f"{name}={shlex.join([sys.executable, '-I', '-S', '-B', str(path)])}")
    text = run(*commands, status=1, output="protocol", options=start).stdout
    assert "Exit status 3" in text and "one action per observation" in text and "Expected an action" in text, text
    report = json.loads((work / "protocol/report.json").read_bytes())
    assert report["drives"]["failed"] == 3 and report["outcomes"]["loud"]["noContact"] == 1
    log = report["cases"][0]["drives"]["loud"][0]["log"]
    assert (work / "protocol" / log).stat().st_size == 65536


def check_refusals(run, work):
    """Nothing starts, and nothing appears on disk, if the comparison could not be trusted."""
    (work / "broken.py").write_text("def policy(view:\n")
    (work / "empty.py").write_text("")
    # A check that was made by another build records another first image.
    other = json.loads((work / "checks/report.json").read_text())
    for case in other["cases"]:
        if "exposures" in case:
            case["exposures"][0]["jpegFnv32"] ^= 1
    (work / "checks/other.json").write_text(json.dumps(other))
    # Labels go into our own record, so a report cannot smuggle anything into them.
    for case in other["cases"]:
        case["levels"]["light"] = "\x1b[2Jdusk"
    (work / "checks/smuggled.json").write_text(json.dumps(other))
    before = sorted(work.rglob("*"))
    for policies, settings, reason in (
            (("straight.py",), {"output": "first"}, "new output directory"),
            (("broken.py",), {"output": "none"}, "broken does not load: SyntaxError"),
            (("empty.py",), {"output": "none"}, "must define policy"),
            (("straight.py", "b/straight.py"), {"output": "none"}, "not b/straight.py"),
            (("straight.py", "straight.py"), {"output": "none"}, "the same name"),
            (("../x=straight.py",), {"output": "none"}, "Policy names"),
            (("a=straight.py", "b=straight.py", "c=straight.py", "d=straight.py", "e=straight.py"), {}, "at most 4"),
            (("straight.py",), {"options": ("--case", "attic")}, "no case attic"),
            (("straight.py",), {"options": ("--case", "narrow,crate=left,light=day")}, "cannot be driven: spawn"),
            (("straight.py",), {"options": ("--max-drives", "7")}, "make 8 drives, more than 7"),
            (("straight.py",), {"options": ("--decisions", "54000", "--repeats", "10")}, "steps in total"),
            (("straight.py",), {"options": ("--delay", "4")}, "delay"),
            (("straight.py",), {"report": work / "checks/other.json"}, "Check the maps again with this build"),
            (("straight.py",), {"report": work / "checks/smuggled.json"}, "Unexpected name"),
            (("straight.py",), {"report": work / "first/report.json"}, "native-sim-check report")):
        done = run(*policies, status=2, **settings)
        assert reason in done.stderr and "Traceback" not in done.stderr, (reason, done)
    assert run("straight.py").stdout.startswith("4 cases x 1 policy x 2 repeats: 8 drives")
    assert sorted(work.rglob("*")) == before, "A refused comparison left files behind"


def check_launch_interrupt(tool, work):
    """Interrupt after the second simulator starts, before the caller has its handle."""
    directory = work / "launch-interrupt"
    command = ["compare.py", shlex.join(tool("lockstep")), str(work / "checks/report.json"),
               str(work / "straight.py"), str(work / "away.py"), "--output", str(directory),
               "--case", "room,crate=left,light=day", "--decisions", "2"]
    start = subprocess.Popen
    children = []

    def interrupt(args, **kwargs):
        child = start(args, **kwargs)
        if "--tape" in args:
            children.append(child)
            if len(children) == 2:
                signal.raise_signal(signal.SIGINT)
        return child

    previous = signal.getsignal(signal.SIGINT)
    try:
        with patch.object(subprocess, "Popen", interrupt), patch.object(sys, "argv", command):
            status = runner.main()
        joined = all(child.returncode is not None for child in children)
    finally:
        # On a regression, keep the lost child's input open until after
        # settlement. Closing it then makes a late tape write deterministic.
        for child in children:
            if child.returncode is None:
                child.communicate(timeout=5)
    record = json.loads((directory / "runs.json").read_bytes())
    assert not record["complete"] and len(record["runs"]) == 1
    assert {p.relative_to(directory).as_posix() for p in directory.glob("tapes/*/*.json")} == {record["runs"][0]["tape"]}
    assert status == 2 and len(children) == 2 and joined and signal.getsignal(signal.SIGINT) == previous


def check_partial(tool, run, work):
    """What is finished stays valid after Ctrl+C or a change of the policy, and is never taken for the whole."""
    with subprocess.Popen(run.command("straight.py", "away.py", output="partial", options=("--decisions", "150")),
                          cwd=work, stdout=subprocess.PIPE, text=True) as process:
        process.stdout.readline()
        deadline = time.monotonic() + 20
        while not list((work / "partial").glob("tapes/*/away-1.json")):
            if process.poll() is not None or time.monotonic() > deadline:
                if process.poll() is None:
                    process.send_signal(signal.SIGINT)
                raise AssertionError("No completed first pair")
            time.sleep(0.01)
        process.send_signal(signal.SIGINT)
        text = process.stdout.read()
        assert process.wait(timeout=30) == 2 and "Interrupted" in text and "PARTIAL: " in text, text
    record = json.loads((work / "partial/runs.json").read_text())
    tapes = {path.relative_to(work / "partial").as_posix() for path in (work / "partial").rglob("tapes/*/*.json")}
    assert not record["complete"] and 1 <= len(tapes) < 16 and tapes == {entry["tape"] for entry in record["runs"]}
    done = subprocess.run([*tool("compare"), work / "partial"], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 1 and "PARTIAL" in done.stdout and "agrees with" in done.stdout

    done = run("straight.py", "editor.py", status=2, output="edited", options=("--decisions", "1"))
    assert "editor.py changed during the comparison" in done.stdout and "PARTIAL: 1 of 16 drives" in done.stdout, done.stdout


def check_spoiled(tool, work):
    """Changed evidence is reported and the saved report stays as it was."""
    copy = work / "spoiled"
    shutil.copytree(work / "first", copy)
    picture, report = copy / "overview-1.jpg", copy / "report.json"
    original, sheet = report.read_bytes(), picture.read_bytes()
    picture.write_bytes(b"keep me")
    done = subprocess.run([*tool("compare"), copy], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 1 and "MISMATCH" in done.stdout and picture.read_bytes() == b"keep me"
    report.unlink()
    done = subprocess.run([*tool("compare"), copy], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 2 and "already exists" in done.stderr
    assert not report.exists() and picture.read_bytes() == b"keep me"
    report.write_bytes(original)
    picture.write_bytes(sheet)
    tape = copy / "tapes/room,crate=left,light=dusk/away-2.json"
    document = json.loads(tape.read_text())
    document["runs"][0][3] = 0.61
    tape.write_text(json.dumps(document))
    before = files(copy)
    done = subprocess.run([*tool("compare"), copy], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 1 and "INVALID EVIDENCE" in done.stdout and "replay exactly" in done.stdout, done.stdout
    assert "MISMATCH" in done.stdout and files(copy) == before
    done = subprocess.run([*tool("compare"), work / "checks"], capture_output=True, text=True, timeout=20, check=False)
    assert done.returncode == 2 and "no runs.json" in done.stderr and not done.stdout


def main(tool):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory).resolve()
        run = Runner(tool, starts(tool, work), work)
        saved = check_comparison(tool, run, work)
        check_retained_images(tool, work, saved)
        check_reruns(run, work, saved)
        check_privacy(run, work)
        check_failures(run, work, saved)
        check_protocol(run, work)
        check_refusals(run, work)
        check_launch_interrupt(tool, work)
        check_partial(tool, run, work)
        check_spoiled(tool, work)
    print("Paired policies, repeats, replays, failures, refusals and partial comparisons agree")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("The comparison test requires enabled assertions")
    program = Path(sys.argv[1]).resolve(strict=True)
    # The app takes the names of its commands. Otherwise they are programs side by side.
    if program.name.startswith("native-sim-"):
        main(lambda name: [str(program.with_name(f"native-sim-{name}"))])
    else:
        main(lambda name: [str(program), f"native-sim-{name}"])
