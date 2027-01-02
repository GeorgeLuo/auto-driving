"""Write a map from nothing with the built command, vary one object in it, and drive and replay both."""

import json
import math
import subprocess
import sys
import tempfile
from pathlib import Path

NATIVE = Path(__file__).resolve().parents[1]
DECISIONS, STEPS = 6, 15


class Tools:
    """Separate executables, or the commands of the packaged app."""

    def __init__(self, paths, directory):
        names = ("map", "check", "lockstep", "replay")
        self.commands = {name: [path] for name, path in zip(names, paths)} if len(paths) == 4 else {
            name: [paths[0], f"native-sim-{name}"] for name in names}
        self.directory = directory

    def __call__(self, name, *args, status=0, stdin=b""):
        done = subprocess.run([*self.commands[name], *map(str, args)], cwd=self.directory, input=stdin, capture_output=True,
                              timeout=30)
        assert done.returncode == status, (name, args, done.returncode, done.stdout[-600:], done.stderr[-600:])
        return done.stdout if status == 0 else (done.stdout + done.stderr).decode()


def author(tools):
    """A bay with a turned crate beside the way of the car, none of it copied from another map."""
    scene = json.loads(tools("map", "new", "bay", "--columns", 7, "--rows", "5.5", "--patch", '{"fps": 50}'))
    assert scene["scenarioId"] == "bay" and scene["map"]["columns"] == 7 and scene["fps"] == 50, scene
    scene["map"]["obstacles"].append({"id": "crate", "x": 0.35, "z": 0.1, "width": 0.6, "depth": 0.3, "height": 0.5,
                                      "rotationRadians": 0.4, "boundary": False})
    scene["map"]["instances"].append({"id": "cone", "asset": "slalom", "x": -1.5, "z": 0.5, "rotationRadians": 0})
    scene["vehicle"].update(radius=0.2, wheelbase=0.3, maxSteeringAngleRadians=math.radians(30))
    scene["camera"].update(height=0.19, pitchDownRadians=0.1)
    (tools.directory / "bay.json").write_text(json.dumps(scene))
    return scene


def measure(tools, scene):
    """The printed sizes follow from the numbers in the file."""
    shown = json.loads(tools("map", "show", "bay.json", "--picture", "plan.jpg"))
    assert shown["classification"] == "non-sensor" and not shown["notes"] and not shown["overlaps"], shown
    car = shown["car"]
    assert math.isclose(car["length"], 0.47 * 0.2 / 0.26, abs_tol=1e-4)
    assert math.isclose(car["turningRadius"], 0.3 / math.tan(math.radians(30)), abs_tol=1e-4)
    assert math.isclose(car["fullSpeedUnitsPerSecond"], scene["vehicle"]["speedUnitsPerFrame"] * 50, abs_tol=1e-4)
    crate = next(entry for entry in shown["objects"] if entry["id"] == "crate")
    half = [0.3 * abs(math.cos(0.4)) + 0.15 * abs(math.sin(0.4)), 0.3 * abs(math.sin(0.4)) + 0.15 * abs(math.cos(0.4))]
    for axis, center, reach in zip("xz", (0.35, 0.1), half):
        assert all(math.isclose(value, center + side * reach, abs_tol=1e-4)
                   for side, value in zip((-1, 1), crate[axis])), (axis, crate)
    # The car stands 0.9 U from the south edge, and the wall is 0.09 U thick inside the room.
    gap = 0.9 - 0.09 - car["length"] / 2
    assert shown["start"]["fits"] and math.isclose(shown["start"]["clearance"], gap, abs_tol=1e-4), shown["start"]
    assert shown["start"]["nearest"] == "wall-south", shown["start"]
    assert (tools.directory / "plan.jpg").read_bytes()[:3] == b"\xff\xd8\xff"
    assert "already exists" in tools("map", "show", "bay.json", "--picture", "plan.jpg", status=2)

    # A non-ASCII ID can be too long for an on-plan label. Preserve it in
    # the measurements and keep the existing picture untouched.
    plan = (tools.directory / "plan.jpg").read_bytes()
    long_name = "棚" * 81
    named = json.loads(json.dumps(scene))
    named["map"]["obstacles"][4]["id"] = long_name
    (tools.directory / "long.json").write_text(json.dumps(named))
    measured = json.loads(tools("map", "show", "long.json", "--picture", "long.jpg"))
    assert measured["objects"][4]["id"] == long_name
    assert (tools.directory / "plan.jpg").read_bytes() == plan

    # Put the crate on the car, and take it out by name.
    moved = json.dumps({"map": {"obstacles": {"crate": {"x": 0, "z": 1.9}}}})
    start = json.loads(tools("map", "show", "bay.json", "--patch", moved))["start"]
    assert start == {"fits": False, "inTheWay": "crate"}, start


def mistakes(tools, scene):
    broken = json.loads(json.dumps(scene))
    broken["map"]["obstacles"][4]["width"] = 0
    broken["map"]["instances"][0]["asset"] = "cone"
    broken["vehicle"]["maxSteeringAngleRadians"] = 35
    del broken["camera"]["near"]
    (tools.directory / "broken.json").write_text(json.dumps(broken))
    printed = tools("check", "broken.json", "--output", "broken", status=1)
    report = json.loads((tools.directory / "broken/report.json").read_text())["cases"][0]
    fields = [problem["field"] for problem in report["problems"]]
    assert fields == ["map.obstacles[4].width", "vehicle.maxSteeringAngleRadians", "camera.near", "map.instances[0].asset"], fields
    assert all(problem["message"] in printed and problem["code"] == "map" for problem in report["problems"]), printed
    assert "(crate) must be a number from 0.001 to 2000 U, not 0" in printed
    assert printed.count("\n  error ") == 4, printed
    broken["map"]["obstacles"][4]["id"] = "棚" * 48
    (tools.directory / "wide.json").write_text(json.dumps(broken))
    tools("check", "wide.json", "--output", "wide", status=1)
    wide = json.loads((tools.directory / "wide/report.json").read_bytes())
    assert len(wide["cases"][0]["problems"]) == 4
    assert all(problem["message"] in tools("map", "show", "broken.json", status=1) for problem in report["problems"])
    (tools.directory / "twice.json").write_text('{"fps": 1, "fps": 2}')
    assert "sets the field fps twice" in tools("check", "twice.json", status=1)
    for bad in (["draw"], ["new"], ["new", "x", "--picture", "a.jpg"], ["fields", "--rows", "3"], ["show", "nowhere.json"],
                ["new", "x", "--patch", '{"map": {"obstacles": {"crate": {"x": 1}}}}']):
        tools("map", *bad, status=2)
    assert "map.columns must be a number from 1 to 1000 U, not 0" in tools("map", "new", "x", "--columns", 0, status=1)


def drive(tools, map_file, tape):
    """Steer blindly. Return every reply and image."""
    requests = [{"type": "observe"}]
    for decision in range(DECISIONS):
        requests += [{"type": "act", "frameIndex": decision * STEPS, "steps": STEPS, "motion": "forward", "steering": -0.05,
                      "throttle": 1}, {"type": "observe"}]
    stdin = "".join(json.dumps(request) + "\n" for request in requests).encode()
    return tools("lockstep", map_file, "--width", 160, "--height", 120, "--tape", tape, stdin=stdin)


def one_factor(tools, scene):
    """Only the crate differs between the two cases, and only the evaluator hears about it."""
    plan = {"version": 1, "common": {"image": {"width": 160, "height": 120}}, "factors": {"crate": {
        "there": {}, "gone": {"patch": {"map": {"obstacles": {"crate": {"remove": True}}}}}}}}
    (tools.directory / "plan.json").write_text(json.dumps(plan))
    tools("check", "bay.json", "--plan", "plan.json", "--output", "cases")
    cases = {name: json.loads((tools.directory / f"cases/maps/bay,crate={name}.json").read_text()) for name in ("there", "gone")}
    assert cases["there"] == scene, "A level without changes rewrote the map"
    assert cases["gone"]["map"]["obstacles"] == scene["map"]["obstacles"][:4], cases["gone"]["map"]["obstacles"]
    cases["gone"]["map"]["obstacles"] = scene["map"]["obstacles"]
    assert cases["gone"] == scene, "The factor changed something besides the crate"

    replies, reports = {}, {}
    for name in cases:
        replies[name] = drive(tools, f"cases/maps/bay,crate={name}.json", f"{name}.json")
        assert drive(tools, f"cases/maps/bay,crate={name}.json", f"{name}-again.json") == replies[name], "A rerun differs"
        for secret in (b"crate", b"cone", b"bay", b"contact", b"obstacle"):
            assert secret not in replies[name].replace(b'"format"', b""), secret
        tape, again = ((tools.directory / f"{file}.json").read_bytes() for file in (name, f"{name}-again"))
        assert tape == again, "The tapes of two equal drives differ"
        reports[name] = json.loads(tools("replay", f"{name}.json"))
        assert reports[name]["verified"] is True and reports[name]["steps"] == DECISIONS * STEPS, reports[name]
    assert replies["there"] != replies["gone"]
    contacts = {name: report["baseline"]["evaluator"]["contactLimitedSteps"] for name, report in reports.items()}
    assert contacts["there"] > 0 and contacts["gone"] == 0, contacts


def shared_car(tools, scene):
    car = tools("map", "car", "bay.json").decode()
    patched = json.loads(tools("map", "show", NATIVE / "maps/room-run6.json", "--patch", car))
    assert patched["car"] == json.loads(tools("map", "show", "bay.json"))["car"] and patched["scenarioId"] == "room-run6"


def reference(tools):
    """The guide holds the reference and the list of objects holds every asset."""
    fields = tools("map", "fields").decode()
    assert fields in (NATIVE / "docs/maps.md").read_text(), "Update the fields in docs/maps.md from native-sim-map fields"
    listed = tools("map", "objects").decode()
    for asset in (NATIVE / "assets/objects").iterdir():
        assert f"  {asset.stem} " in listed, asset.stem
    assert "oiled-oak" in listed and "the car passes through" in listed


def main():
    with tempfile.TemporaryDirectory(prefix="native map ") as work:
        tools = Tools(sys.argv[1:], Path(work))
        scene = author(tools)
        measure(tools, scene)
        mistakes(tools, scene)
        one_factor(tools, scene)
        shared_car(tools, scene)
        reference(tools)
    print("A new map was written, measured, varied by one object, driven and replayed")


if __name__ == "__main__":
    main()
