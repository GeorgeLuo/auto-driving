import json
import math
import tempfile
import unittest
from pathlib import Path

from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import relative_pose
from scripts.spatial_benchmark.view import _scene, _walls, render


class ViewTests(unittest.TestCase):
    def test_page_uses_the_spec_grade_and_the_recorded_grid(self):
        with tempfile.TemporaryDirectory() as folder:
            trial = Path(folder) / "recorded" / "V1"
            trial.mkdir(parents=True)
            (trial / "summary.json").write_text(json.dumps({
                "trial": "V1", "map": "fork-two-rooms", "seed": 500,
                "slam": "handicapped",
                "spec": {"passed": False, "decisions": 1, "failed_checks": ["coverage"]},
            }), encoding="utf-8")
            first_frame = {
                "decision": 1,
                "true_pose": [0.0, 0.0, 0.0],
                "origin_fix": {"x": 0.1, "z": 0.0, "heading": 0.0},
                "grid": {"columns": 1.0, "rows": 1.0, "resolution": 0.5},
                "grid_diffs": [[0, 0], [1, 2]],
                "frontiers": [],
                "envelope": {"bearings": [], "tau": [], "provenance": []},
            }
            second_frame = {**first_frame, "decision": 2, "grid": None, "grid_diffs": [[1, -1]]}
            (trial / "timeline.jsonl").write_text(
                json.dumps(first_frame) + "\n" + json.dumps(second_frame) + "\n", encoding="utf-8",
            )
            out = Path(folder) / "view"
            render({"pure": [], "handicapped": [Path(folder) / "recorded"], "keyframe": []}, out)
            page = (out / "index.html").read_text(encoding="utf-8")
            panel = (out / "handicapped" / "V1.js").read_text(encoding="utf-8")
            payload = json.loads(panel.splitlines()[-1].split(" = ", 1)[1].removesuffix(";"))
            self.assertIn("Spec rubric", page)
            self.assertIn('const TRIAL_PANELS = {"V1": ["handicapped"]}', page)
            self.assertEqual(payload["grade"], {"passed": False, "decision": 1})
            self.assertEqual([frame["decision"] for frame in payload["frames"]], [1, 2])
            self.assertEqual(payload["frames"][0]["grid_diffs"], [[0, 0], [1, 2]])
            self.assertEqual(payload["frames"][1]["grid_diffs"], [[1, -1]])
            self.assertIn(json.dumps(_walls("fork-two-rooms", 500), separators=(",", ":")), panel)
            self.assertNotIn(json.dumps(_walls("fork-two-rooms"), separators=(",", ":")), panel)

    def test_page_styles_every_recorded_frontier_status(self):
        statuses = ["open", "unresolved", "unreachable"]
        with tempfile.TemporaryDirectory() as folder:
            trial = Path(folder) / "recorded" / "C2"
            trial.mkdir(parents=True)
            (trial / "summary.json").write_text(json.dumps({
                "trial": "C2", "map": "fork-two-rooms", "seed": None, "slam": "keyframe",
                "spec": {"passed": False, "decisions": 1, "failed_checks": ["coverage"]},
            }), encoding="utf-8")
            (trial / "timeline.jsonl").write_text(json.dumps({
                "decision": 1, "true_pose": [0.0, 0.0, 0.0], "origin_fix": None,
                "grid": {"columns": 1.0, "rows": 1.0, "resolution": 0.5}, "grid_diffs": [],
                "frontiers": [{"frontier_id": f"frontier-{index}", "x": 0.1 * index, "z": 0.0, "status": status}
                              for index, status in enumerate(statuses)],
                "envelope": {"bearings": [], "tau": [], "provenance": []},
            }) + "\n", encoding="utf-8")
            out = Path(folder) / "view"
            render({"pure": [], "handicapped": [], "keyframe": [Path(folder) / "recorded"]}, out)
            page = (out / "index.html").read_text(encoding="utf-8")
            panel = (out / "keyframe" / "C2.js").read_text(encoding="utf-8")
            payload = json.loads(panel.splitlines()[-1].split(" = ", 1)[1].removesuffix(";"))
            styled = json.loads(page.split("const FRONTIER_COLOR = ", 1)[1].split(";\n", 1)[0])
            self.assertEqual([item["status"] for item in payload["frames"][0]["frontiers"]], statuses)
            self.assertEqual(sorted(styled), sorted(statuses))

    def test_walls_use_place_zero(self):
        scene, origin = _scene("fork-two-rooms")
        box = scene.boxes[0]
        cosine, sine = math.cos(box.rotation), math.sin(box.rotation)
        lx, lz = -box.width / 2, -box.depth / 2
        forward, left, _ = relative_pose(
            origin,
            SimPose(0, box.x + lx * cosine + lz * sine, box.z - lx * sine + lz * cosine, 0.0),
            scene.full_speed,
        )
        self.assertEqual(_walls("fork-two-rooms")[0][0], [round(forward, 4), round(left, 4)])

    def test_walls_follow_the_recorded_spawn_seed(self):
        scene, origin = _scene("fork-two-rooms", 500)
        box = scene.boxes[0]
        cosine, sine = math.cos(box.rotation), math.sin(box.rotation)
        lx, lz = -box.width / 2, -box.depth / 2
        forward, left, _ = relative_pose(
            origin,
            SimPose(0, box.x + lx * cosine + lz * sine, box.z - lx * sine + lz * cosine, 0.0),
            scene.full_speed,
        )
        self.assertEqual(_walls("fork-two-rooms", 500)[0][0], [round(forward, 4), round(left, 4)])
        self.assertNotEqual(origin.heading, _scene("fork-two-rooms")[1].heading)
