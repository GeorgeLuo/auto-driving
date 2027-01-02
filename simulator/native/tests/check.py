"""Check a mixed set of maps with the built command, then drive and rerun its cases."""

import json
import math
import shlex
import signal
import subprocess
import sys
import tempfile
from pathlib import Path

NATIVE = Path(__file__).resolve().parents[1]
PLAN = {
    "version": 1,
    "common": {"image": {"width": 80, "height": 60}},
    "factors": {
        "lag": {"none": {}, "long": {"patch": {"fidelity": {"startupLagMs": 200}}}},
        "light": {"supplied": {}, "dim": {"patch": {"map": {"light": {"lux": 20}}}}},
        "camera": {"standard": {}, "picar": {"image": {"rendering": "picar"}}},
    },
}


def development_maps(directory):
    """Write rooms that no other test or example uses, including bad ones."""

    def room(*obstacles):
        boxes = [{"id": name, "x": x, "z": z, "width": width, "depth": depth, "height": 0.8, "rotationRadians": turn,
                  "boundary": False} for name, x, z, width, depth, turn in obstacles]
        return {
            "scenarioId": "check-development-room",
            "map": {"columns": 5, "rows": 7, "obstacles": boxes},
            "spawn": {"x": 0.2, "z": 2.4, "headingRadians": -math.pi / 2},
            "vehicle": {"speedUnitsPerFrame": 0.04, "wheelbase": 0.46, "radius": 0.26, "maxSteeringAngleRadians": 0.6},
            "camera": {"height": 0.19, "pitchDownRadians": 0.12, "verticalFovDegrees": 62, "near": 0.03, "far": 14,
                       "barrelDistortion": 0.06, "vignette": 0.1},
            "materials": {"floor": [134, 126, 112], "obstacle": [150, 74, 52], "wall": [212, 216, 206], "seed": 12,
                          "textureScale": 1},
            "fps": 40,
        }

    chest = ("chest", -1.1, -0.4, 0.7, 0.5, 0.3)
    texts = {
        "open": json.dumps(room(chest)),
        "shelf": json.dumps(room(chest, ("shelf", 0.2, 1.95, 1.8, 0.2, 0))),
        "pallet": json.dumps(room(chest, ("pallet", 0.3, 2.3, 0.6, 0.6, 0))),
        "cut-off": json.dumps(room(chest))[:300],
    }
    for name, text in texts.items():
        (directory / f"{name}.json").write_text(text)
    return [directory / f"{name}.json" for name in texts]


def files(directory):
    return {path.relative_to(directory).as_posix(): path.read_bytes() for path in directory.rglob("*") if path.is_file()}


def checksum(data):
    value = 2166136261
    for byte in data:
        value = (value ^ byte) * 16777619 % 2**32
    return value


def observe_drive(command, case, directory):
    """Repeat both exposures of a case with the lockstep command that it records."""
    steps = case["exposures"][1]["frameIndex"]
    act = {"type": "act", "frameIndex": 0, "steps": steps, "motion": "forward", "steering": 0, "throttle": 1}
    requests = "".join(json.dumps(request) + "\n" for request in ({"type": "observe"}, act, {"type": "observe"}))
    output = subprocess.run([*command, *case["lockstep"], "--format", "jpeg"], cwd=directory, input=requests.encode(),
                            capture_output=True, timeout=20, check=True).stdout
    views = []
    while output:
        line, output = output.split(b"\n", 1)
        reply = json.loads(line)
        if reply.pop("type") == "observation":
            image, output = output[:reply["bytes"]], output[reply["bytes"]:]
            views.append((image, reply | {"jpegFnv32": checksum(image)}))
    return views


def check_batch(check, lockstep, maps, work):
    """Every case gets its own result, whatever happens to the others."""
    plan, before = work / "plan.json", files(work)
    plan.write_text(json.dumps(PLAN))
    run = [*check, *maps, "--plan", plan, "--output"]
    done = subprocess.run([*run, work / "first"], capture_output=True, text=True, timeout=30, check=False)
    assert done.returncode == 1 and not done.stderr, done.stderr
    assert "32 cases" in done.stdout and "8 ok, 8 with warnings, 16 with errors" in done.stdout, done.stdout
    assert "all cases: Forward is blocked by shelf after" in done.stdout, done.stdout
    saved = files(work / "first")
    report = json.loads(saved["report.json"])
    cases = {case["id"]: case for case in report["cases"]}
    assert len(cases) == 32 and next(iter(cases)) == "open,camera=standard,lag=none,light=supplied"
    for name, status, code in (("open", "ok", None), ("shelf", "warning", "forward"), ("pallet", "error", "spawn"),
                               ("cut-off", "error", "map")):
        mine = [case for case in report["cases"] if case["map"] == name]
        assert len(mine) == 8 and all(case["status"] == status for case in mine), mine
        assert all([problem["code"] for problem in case["problems"]][:1] == ([code] if code else []) for case in mine)
        assert report["maps"][name] == {"cases": 8, "ok": 0, "warning": 0, "error": 0} | {status: 8}

    # Reports name files and never directories, and the inputs stay as they were.
    assert str(work) not in json.dumps(report) and {name: files(work)[name] for name in before} == before

    usable = [case for case in report["cases"] if case["status"] != "error"]
    for case in usable:
        first, last = observe_drive(lockstep, case, work / "first")
        assert first[0] == saved[case["firstImage"]], "A driver gets another first image"
        assert [first[1], last[1]] == case["exposures"], "A driver gets other exposures"
    assert {name for name in saved if name.startswith("images/")} == {case["firstImage"] for case in usable}
    lag = {case["levels"]["lag"]: case["probe"]["forward"]["firstMotionSeconds"] for case in usable}
    assert lag == {"none": 0.025, "long": 0.225}, lag
    # Light reaches only the photographic camera, and lag never changes a first image.
    assert ["open,camera=standard,lag=long,light=dim", "open,camera=standard,lag=long,light=supplied",
            "open,camera=standard,lag=none,light=dim", "open,camera=standard,lag=none,light=supplied"] in (
        sorted(group) for group in report["identicalFirstImages"])
    assert len({saved[case["firstImage"]] for case in usable if case["map"] == "open"}) == 3

    subprocess.run([*run, work / "second"], capture_output=True, timeout=30, check=False)
    assert files(work / "second") == saved, "The same plan gave other files"
    return cases, saved


def check_reruns(check, maps, work, cases, saved):
    """A single case gives its result from the batch, by name or from its saved map."""
    name = "shelf,camera=picar,lag=long,light=dim"
    expected, image = cases[name], saved[cases[name]["firstImage"]]
    done = subprocess.run([*check, *maps, "--plan", work / "plan.json", "--case", "shelf,light=dim,camera=picar,lag=long",
                           "--output", work / "one"], capture_output=True, text=True, timeout=20, check=True)
    assert name in done.stdout and "1 case " in done.stdout
    one = files(work / "one")
    assert json.loads(one["report.json"])["cases"] == [expected] and one[expected["firstImage"]] == image

    scene, *options = expected["lockstep"]
    subprocess.run([*check, work / "first" / scene, *options, "--output", work / "saved"], capture_output=True, timeout=20,
                   check=True)
    again = files(work / "saved")
    case = json.loads(again["report.json"])["cases"][0]
    assert case["id"] == name and again[case["firstImage"]] == image
    assert case["settingsFnv32"] == expected["settingsFnv32"] and case["exposures"] == expected["exposures"]


def check_planning(check, maps, work):
    """List cases without running them, and refuse bad requests before any work."""

    def listed(*options, text=None):
        done = subprocess.run([*check, *maps[:2], *options, "--list"], input=text, capture_output=True, text=True,
                              timeout=10, check=True)
        return done.stdout.splitlines()

    plan = ("--plan", work / "plan.json")
    assert len(listed(*plan)) == 16 and listed() == ["open", "shelf"]
    alone = ["lag=long", "light=dim", "camera=picar"]
    expected = ["open", *(f"open,{level}" for level in alone), "shelf", *(f"shelf,{level}" for level in alone)]
    assert listed(*plan, "--one-at-a-time") == listed("--plan", "/dev/stdin", "--one-at-a-time", text=json.dumps(PLAN)) == expected
    assert listed("--case", "shelf") == ["shelf"]
    assert listed("--case", "open", "--case", "shelf", "--max-cases", "2") == ["open", "shelf"]

    conflict = work / "conflict.json"
    conflict.write_text(json.dumps(PLAN | {"common": {"patch": {"map": {"light": {"lux": 90}}}}}))
    here = work / "plans"
    here.mkdir()
    (here / "maps.json").write_text(json.dumps({"version": 1, "maps": {"room": "../open.json"}}))
    done = subprocess.run([*check, "--plan", here / "maps.json"], capture_output=True, text=True, timeout=10, check=True)
    assert done.stdout.startswith("ok       room\n"), "Maps are relative to their plan"
    shipped = [*check, "--plan", NATIVE / "tools/example-plan.json"]
    names = subprocess.run([*shipped, "--list"], capture_output=True, text=True, timeout=10, check=True).stdout.splitlines()
    assert len(names) == 64
    done = subprocess.run([*shipped, "--case", names[0], "--case", names[-1]], capture_output=True, text=True, timeout=20,
                          check=True)
    assert "2 cases" in done.stdout and "2 ok" in done.stdout, done.stdout

    before, output = files(work), ("--output", work / "refused")
    for options, reason in (((*maps, *plan, "--output", work / "first"), "new output directory"),
                            ((*maps, "--plan", conflict, *output), "common and light=dim both set map.light.lux"),
                            ((*maps, "--plan", here / "maps.json", *output), "either in the plan or on the command line"),
                            ((*maps, *plan, "--max-cases", "31", *output), "more than 31 cases"),
                            ((*maps, *plan, "--case", "open,light=off", *output), "Unknown case"),
                            ((*maps, "--case", "open", "--case", "shelf", "--max-cases", "1", *output),
                             "Too many selections with --case"),
                            ((*maps, *plan, "--width", "160", *output), "both set image.width"),
                            ((maps[0], maps[0], *output), "Two maps are called open"),
                            ((*maps, "--patch", '{"fps":null}', *output), "null"),
                            ((*maps, *output, "--verbose", "1"), "Unknown option"), ((*maps, "--output"), "Missing value"),
                            ((*maps, "--list", *output), "--list"), (output, "Name a map")):
        done = subprocess.run([*check, *options], capture_output=True, text=True, timeout=10, check=False)
        assert done.returncode == 2 and not done.stdout and reason in done.stderr, (options, done)
    assert files(work) == before and not list(work.glob(".recording-*")), "A refused request left files behind"


def check_interruption(check, maps, work, saved):
    """A closed terminal loses no results. Ctrl+C publishes nothing and cleans up."""
    with subprocess.Popen([*check, *maps, "--plan", work / "plan.json", "--output", work / "piped"],
                          stdout=subprocess.PIPE) as process:
        process.stdout.readline()
        process.stdout.close()
        assert process.wait(timeout=20) == 1 and files(work / "piped") == saved

    factors = {"seed": {str(seed): {"patch": {"materials": {"seed": seed}}} for seed in range(200)}}
    (work / "long.json").write_text(json.dumps({"version": 1, "factors": factors}))
    with subprocess.Popen([*check, maps[0], "--plan", work / "long.json", "--width", "640", "--height", "480", "--output",
                           work / "long"], stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        process.stdout.readline()
        assert list(work.glob(".recording-*")) and not (work / "long").exists()
        process.send_signal(signal.SIGINT)
        _, diagnostics = process.communicate(timeout=20)
    assert process.returncode == 2 and b"Nothing was saved" in diagnostics, diagnostics
    assert not list(work.glob(".recording-*")) and not (work / "long").exists()


def check_example(lockstep, report):
    """The example drives exactly the usable cases, each with its own settings."""
    example = [sys.executable, "-I", "-S", "-B", NATIVE / "tools/lockstep.py", shlex.join(lockstep)]
    done = subprocess.run([*example, "--checked", report, "--decisions", "2"], capture_output=True, text=True, timeout=30,
                          check=True)
    rows = [line.split() for line in done.stdout.splitlines()[1:]]
    cases = json.loads(report.read_text())["cases"]
    assert [row[0] for row in rows] == [case["id"] for case in cases if case["status"] != "error"]
    assert done.stdout.count("identical") == 16
    # Each map gives two different drives with the standard camera, for its two lags, and four with PiCar.
    assert len({row[-1] for row in rows}) == 12, done.stdout
    for options in (("--checked", report, "--seeds", "2"), ("--checked", report, report), (),
                    ("--checked", report.parent / "nothing.json")):
        done = subprocess.run([*example, *options], capture_output=True, timeout=10, check=False)
        assert done.returncode == 2 and not done.stdout, options


def check_edits(lockstep, report):
    """A stale or malformed case must stop the batch before the first trial."""
    example = [sys.executable, "-I", "-S", "-B", NATIVE / "tools/lockstep.py", shlex.join(lockstep)]
    copy = report.with_name("changed.json")

    def refuses(document):
        copy.write_text(json.dumps(document))
        done = subprocess.run([*example, "--checked", copy, "--decisions", "1"], capture_output=True, timeout=10,
                              check=False)
        assert done.returncode == 2 and not done.stdout and b"Traceback" not in done.stderr, done

    document = json.loads(report.read_bytes())
    refuses({})
    refuses(document | {"kind": "trial"})
    good = [case for case in document["cases"] if case["status"] == "ok"]
    first, last = good[0], good[-1]
    for invalid in (first, last | {"lockstep": []}, last | {"mapFile": first["mapFile"]},
                    last | {"lockstep": [*last["lockstep"], "--patch", '{"fps":30}']},
                    last | {"image": last["image"] | {"width": 160}}):
        refuses(document | {"cases": [first, invalid]})

    # Even a change that would leave the first picture alone invalidates the run.
    scene = report.parent / last["mapFile"]
    original = scene.read_bytes()
    scene.write_text(json.dumps(json.loads(original) | {"fps": 30}))
    try:
        refuses(document)
    finally:
        scene.write_bytes(original)


def main(check, lockstep):
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory).resolve()
        maps = development_maps(work)
        cases, saved = check_batch(check, lockstep, maps, work)
        check_reruns(check, maps, work, cases, saved)
        check_planning(check, maps, work)
        check_interruption(check, maps, work, saved)
        check_example(lockstep, work / "first/report.json")
        check_edits(lockstep, work / "first/report.json")
    print("Mixed batches, drives, reruns, refused plans and interrupted checks agree")


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("The check test requires enabled assertions")
    programs = [str(Path(path).resolve(strict=True)) for path in sys.argv[1:]]
    # The app takes the names of both commands. They are separate programs otherwise.
    if len(programs) == 1:
        main([programs[0], "native-sim-check"], [programs[0], "native-sim-lockstep"])
    else:
        main([programs[0]], [programs[1]])
