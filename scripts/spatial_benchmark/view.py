"""Draw the evidence recording: the belief map, the path, and the spec grade.

The page reads the timeline ``--diagnostic evidence`` already writes. Cell
values stay the grid codes from that recording.
"""

from __future__ import annotations

import json
import math
from pathlib import Path

from implementations.decision_cycle.memory.shared.spatial_understanding.mapping.grid import FREE, OCCUPIED, PRIOR, UNKNOWN
from scripts.spatial_benchmark.run import MAPS_DIR, seeded_spawn
from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Scene, relative_pose

SYSTEMS = {"pure": "oracle", "handicapped": "handicapped", "keyframe": "keyframe"}
# Stroke colour for each frontier status the mapper publishes. Only open
# frontiers can be chosen; the others stay in the map in their own colour.
FRONTIER_COLOR = {"open": "#a3e635", "unresolved": "#e879f9", "unreachable": "#94a3b8"}
FRONTIER_TARGET = "#22d3ee"


def render(recordings: dict[str, list[Path]], out: Path) -> None:
    """Write a spec-grade page for the evidence directories under ``recordings``."""
    out.mkdir(parents=True, exist_ok=True)
    trials: dict[str, dict[str, Path]] = {}
    for system, roots in recordings.items():
        if system not in SYSTEMS:
            raise ValueError(f"unknown system {system}")
        for root in roots:
            if not root.is_dir():
                continue
            for summary_path in sorted(root.glob("*/summary.json")):
                summary = json.loads(summary_path.read_text(encoding="utf-8"))
                if "spec" not in summary or not (summary_path.parent / "timeline.jsonl").is_file():
                    continue
                if summary["slam"] != SYSTEMS[system]:
                    raise ValueError(f"{summary_path} records {summary['slam']}, expected {SYSTEMS[system]}")
                trials.setdefault(summary["trial"], {})[system] = summary_path.parent
    order = [trial_id for trial_id in _preferred_order() if trial_id in trials]
    order.extend(sorted(set(trials) - set(order)))
    for trial_id in order:
        for system, folder in trials[trial_id].items():
            payload = _trial_payload(folder)
            destination = out / system
            destination.mkdir(parents=True, exist_ok=True)
            (destination / f"{trial_id}.js").write_text(
                f"window.SPEC_PANELS = window.SPEC_PANELS || {{}};\n"
                f"window.SPEC_PANELS[{json.dumps(system)}] = {json.dumps(payload, separators=(',', ':'))};\n",
                encoding="utf-8",
            )
    (out / "index.html").write_text(_page({trial_id: list(trials[trial_id]) for trial_id in order}), encoding="utf-8")


def _preferred_order() -> list[str]:
    return ["V1", "V2", "V3", "C1", "C2", "C3", "S1", "S2", "S3", "P1", "P2", "P3", "A1", "A2", "A3", "X", "O1", "O2"]


def _trial_payload(folder: Path) -> dict:
    summary = json.loads((folder / "summary.json").read_text(encoding="utf-8"))
    spec = summary["spec"]
    targets = _targets(folder / "trace.jsonl")
    frames = []
    grid = None
    with (folder / "timeline.jsonl").open(encoding="utf-8") as handle:
        for line in handle:
            if not line.strip():
                continue
            row = json.loads(line)
            if grid is None:
                grid = row["grid"]
            fix = row.get("origin_fix")
            envelope = row.get("envelope") or {}
            frames.append({
                "decision": row["decision"],
                "true_pose": [round(float(value), 4) for value in row["true_pose"]],
                "est_pose": None if fix is None else [round(float(fix[key]), 4) for key in ("x", "z", "heading")],
                "grid_diffs": row["grid_diffs"],
                "frontiers": [
                    {"id": item["frontier_id"], "x": round(item["x"], 4), "z": round(item["z"], 4), "status": item["status"]}
                    for item in row.get("frontiers") or []
                ],
                "envelope": {
                    "bearings": envelope.get("bearings") or [],
                    "tau": envelope.get("tau") or [],
                    "provenance": envelope.get("provenance") or [],
                },
                "target": targets.get(row["decision"]),
            })
    resolution = float(grid["resolution"])
    map_name = summary["map"]
    return {
        "grade": {"passed": spec["passed"], "decision": spec["decisions"]},
        "grid": {
            "columns": float(grid["columns"]),
            "rows": float(grid["rows"]),
            "resolution": resolution,
            "shape": [math.ceil(float(grid["columns"]) / resolution), math.ceil(float(grid["rows"]) / resolution)],
        },
        "walls": _walls(map_name, summary.get("seed")),
        "radius": _radius(map_name),
        "frames": frames,
    }


def _targets(path: Path) -> dict[int, str | None]:
    if not path.is_file():
        return {}
    found = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        if line:
            item = json.loads(line)
            found[int(item["decision"])] = item.get("target")
    return found


def _scene(map_name: str, seed: int | None = None) -> tuple[Scene, SimPose]:
    """Place 0 is the pose the trial loaded, including its recorded spawn seed."""
    document = json.loads((MAPS_DIR / f"{map_name}.json").read_text(encoding="utf-8"))
    spawn = document["spawn"] if seed is None else seeded_spawn(document["spawn"], seed)
    return Scene.from_map(document), SimPose(0, float(spawn["x"]), float(spawn["z"]), float(spawn["headingRadians"]))


def _walls(map_name: str, seed: int | None = None) -> list[list[list[float]]]:
    scene, origin = _scene(map_name, seed)
    walls = []
    for box in scene.boxes:
        cosine, sine = math.cos(box.rotation), math.sin(box.rotation)
        corners = []
        for lx, lz in ((-box.width / 2, -box.depth / 2), (box.width / 2, -box.depth / 2),
                       (box.width / 2, box.depth / 2), (-box.width / 2, box.depth / 2)):
            rx, rz, _ = relative_pose(
                origin, SimPose(0, box.x + lx * cosine + lz * sine, box.z - lx * sine + lz * cosine, 0.0),
                scene.full_speed,
            )
            corners.append([round(rx, 4), round(rz, 4)])
        walls.append(corners)
    return walls


def _radius(map_name: str) -> float:
    scene, _ = _scene(map_name)
    return round(scene.action_seconds(scene.radius), 5)


def _page(trials: dict[str, list[str]]) -> str:
    options = "\n".join(f'<option value="{trial}">{trial}</option>' for trial in trials)
    legend = " ".join(
        [f'<span style="color:{FRONTIER_TARGET}">&#9673; target</span>']
        + [f'<span style="color:{color}">&#9675; {status}</span>' for status, color in FRONTIER_COLOR.items()]
    )
    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width, initial-scale=1" />
<title>Spec rubric</title>
<style>
  body {{ margin: 0; background: #0f131a; color: #e6edf5; font: 14px/1.4 -apple-system, BlinkMacSystemFont, "Segoe UI", sans-serif; }}
  header {{ display: flex; gap: 16px; align-items: center; padding: 12px 16px; border-bottom: 1px solid #283244; }}
  h1 {{ margin: 0; font-size: 16px; }}
  select {{ background: #171d27; color: inherit; border: 1px solid #283244; border-radius: 6px; padding: 6px 8px; }}
  main {{ display: grid; grid-template-columns: repeat(3, 1fr); gap: 12px; padding: 12px; }}
  @media (max-width: 900px) {{ main {{ grid-template-columns: 1fr; }} }}
  section {{ background: #171d27; border: 1px solid #283244; border-radius: 8px; padding: 10px; }}
  h2 {{ margin: 0 0 6px; font-size: 13px; color: #93a1b5; font-weight: 600; }}
  .grade {{ font-size: 28px; font-weight: 700; }}
  .grade.pass {{ color: #22c55e; }}
  .grade.fail {{ color: #ef4444; }}
  .grade.missing {{ color: #93a1b5; font-size: 16px; }}
  canvas {{ width: 100%; height: 420px; background: #0a0d12; border-radius: 6px; display: block; }}
  .row {{ display: flex; gap: 8px; align-items: center; margin-top: 8px; }}
  input[type=range] {{ flex: 1; }}
  .tick {{ font-family: ui-monospace, Menlo, monospace; font-size: 12px; color: #93a1b5; min-width: 7em; text-align: right; }}
  .legend {{ display: flex; gap: 12px; font-size: 12px; color: #93a1b5; }}
</style>
</head>
<body>
<header><h1>Spec rubric</h1><select id="trial">{options}</select><span class="legend">Frontiers: {legend}</span></header>
<main>
  <section data-system="pure"><h2>Pure oracle</h2><div class="grade"></div><canvas width="640" height="480"></canvas><div class="row"><input type="range"><span class="tick"></span></div></section>
  <section data-system="handicapped"><h2>Handicapped oracle</h2><div class="grade"></div><canvas width="640" height="480"></canvas><div class="row"><input type="range"><span class="tick"></span></div></section>
  <section data-system="keyframe"><h2>Keyframe</h2><div class="grade"></div><canvas width="640" height="480"></canvas><div class="row"><input type="range"><span class="tick"></span></div></section>
</main>
<script>
const TRIAL_PANELS = {json.dumps(trials)};
const FRONTIER_COLOR = {json.dumps(FRONTIER_COLOR)};
const COLOR = {{
  {FREE}: [22, 101, 52, 235],
  {PRIOR}: [217, 119, 6, 240],
  {OCCUPIED}: [239, 68, 68, 255]
}};
const panels = [...document.querySelectorAll("section")].map(section => ({{
  system: section.dataset.system,
  grade: section.querySelector(".grade"),
  canvas: section.querySelector("canvas"),
  ctx: section.querySelector("canvas").getContext("2d"),
  slider: section.querySelector("input"),
  tick: section.querySelector(".tick"),
  cache: new Map(),
  data: null,
}}));
const offscreen = document.createElement("canvas");
const off = offscreen.getContext("2d");

function project(canvas, cam, x, z) {{
  return [canvas.width / 2 + (x - cam.cx) * cam.scale, canvas.height / 2 - (z - cam.cz) * cam.scale];
}}
function gridAt(panel, index) {{
  const [nx, nz] = panel.data.grid.shape;
  const key = Math.floor(index / 25) * 25;
  const cells = (panel.cache.get(key) || new Int16Array(nx * nz).fill({UNKNOWN})).slice();
  for (let i = key; i <= index && i < panel.data.frames.length; i++) {{
    for (const [cell, value] of panel.data.frames[i].grid_diffs) cells[cell] = value;
  }}
  return cells;
}}
function prepare(panel) {{
  const [nx, nz] = panel.data.grid.shape;
  const cells = new Int16Array(nx * nz).fill({UNKNOWN});
  panel.cache = new Map([[0, cells.slice()]]);
  panel.data.frames.forEach((frame, index) => {{
    for (const [cell, value] of frame.grid_diffs) cells[cell] = value;
    if ((index + 1) % 25 === 0 || index === panel.data.frames.length - 1) panel.cache.set(index + 1, cells.slice());
  }});
}}
function draw(panel) {{
  const data = panel.data;
  const canvas = panel.canvas;
  const ctx = panel.ctx;
  if (!data) {{
    panel.grade.textContent = "not recorded";
    panel.grade.className = "grade missing";
    panel.tick.textContent = "";
    ctx.fillStyle = "#0a0d12";
    ctx.fillRect(0, 0, canvas.width, canvas.height);
    return;
  }}
  const index = Number(panel.slider.value);
  const frame = data.frames[index];
  const spec = data.grade;
  panel.grade.textContent = `${{spec.passed ? "PASS" : "FAIL"}} at ${{spec.decision}}`;
  panel.grade.className = "grade " + (spec.passed ? "pass" : "fail");
  panel.tick.textContent = `Decision ${{frame.decision}}`;
  ctx.fillStyle = "#0a0d12";
  ctx.fillRect(0, 0, canvas.width, canvas.height);
  const grid = data.grid;
  const [nx, nz] = grid.shape;
  const cells = gridAt(panel, index);
  if (offscreen.width !== nx || offscreen.height !== nz) {{ offscreen.width = nx; offscreen.height = nz; }}
  const image = off.createImageData(nx, nz);
  for (let i = 0; i < nx; i++) {{
    for (let j = 0; j < nz; j++) {{
      const color = COLOR[cells[i * nz + j]];
      if (!color) continue;
      const pixel = ((nz - 1 - j) * nx + i) * 4;
      image.data[pixel] = color[0]; image.data[pixel + 1] = color[1];
      image.data[pixel + 2] = color[2]; image.data[pixel + 3] = color[3];
    }}
  }}
  off.putImageData(image, 0, 0);
  const cam = panel.cam;
  const [x0, y1] = project(canvas, cam, -grid.columns / 2, -grid.rows / 2);
  const [x1, y0] = project(canvas, cam, grid.columns / 2, grid.rows / 2);
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(offscreen, x0, y0, x1 - x0, y1 - y0);
  ctx.imageSmoothingEnabled = true;
  ctx.lineJoin = "round";
  ctx.strokeStyle = "#64748b";
  ctx.fillStyle = "rgba(100,116,139,0.22)";
  ctx.lineWidth = 1.2;
  for (const wall of data.walls) {{
    ctx.beginPath();
    wall.forEach((point, i) => {{
      const [px, py] = project(canvas, cam, point[0], point[1]);
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    }});
    ctx.closePath(); ctx.fill(); ctx.stroke();
  }}
  ctx.strokeStyle = "#38bdf8"; ctx.lineWidth = 1.8; ctx.beginPath();
  for (let i = 0; i <= index; i++) {{
    const [px, py] = project(canvas, cam, data.frames[i].true_pose[0], data.frames[i].true_pose[1]);
    i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
  }}
  ctx.stroke();
  if (frame.est_pose) {{
    ctx.strokeStyle = "#facc15"; ctx.lineWidth = 1.5; ctx.setLineDash([4, 3]); ctx.beginPath();
    for (let i = 0; i <= index; i++) {{
      const pose = data.frames[i].est_pose;
      if (!pose) continue;
      const [px, py] = project(canvas, cam, pose[0], pose[1]);
      i ? ctx.lineTo(px, py) : ctx.moveTo(px, py);
    }}
    ctx.stroke(); ctx.setLineDash([]);
  }}
  for (const frontier of frame.frontiers) {{
    const color = FRONTIER_COLOR[frontier.status] || FRONTIER_COLOR.unreachable;
    const [fx, fy] = project(canvas, cam, frontier.x, frontier.z);
    const chosen = frontier.id === frame.target;
    ctx.strokeStyle = chosen ? "{FRONTIER_TARGET}" : color;
    ctx.lineWidth = chosen ? 2.2 : 1.6;
    ctx.beginPath(); ctx.arc(fx, fy, chosen ? 6 : 4, 0, Math.PI * 2); ctx.stroke();
  }}
  const envelope = frame.envelope;
  if (envelope && envelope.bearings.length) {{
    const pose = frame.est_pose || frame.true_pose;
    const colors = {{ parallax_verified: "rgba(34,197,94,0.55)", prior_only: "rgba(245,158,11,0.55)", contact_verified: "rgba(239,68,68,0.8)", abstain: "rgba(148,163,184,0.3)" }};
    for (let k = 0; k < envelope.bearings.length; k++) {{
      const angle = pose[2] + envelope.bearings[k];
      const reach = envelope.tau[k];
      const [sx, sy] = project(canvas, cam, pose[0], pose[1]);
      const [ex, ey] = project(canvas, cam, pose[0] + reach * Math.cos(angle), pose[1] + reach * Math.sin(angle));
      ctx.strokeStyle = colors[envelope.provenance[k]] || "rgba(148,163,184,0.3)";
      ctx.lineWidth = 1.1;
      ctx.beginPath(); ctx.moveTo(sx, sy); ctx.lineTo(ex, ey); ctx.stroke();
    }}
  }}
  const radius = Math.max(4, data.radius * cam.scale);
  const drawPose = (pose, color) => {{
    const [vx, vy] = project(canvas, cam, pose[0], pose[1]);
    ctx.strokeStyle = color; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(vx, vy, radius, 0, Math.PI * 2); ctx.stroke();
    ctx.beginPath(); ctx.moveTo(vx, vy);
    ctx.lineTo(vx + (radius + 10) * Math.cos(pose[2]), vy - (radius + 10) * Math.sin(pose[2]));
    ctx.stroke();
  }};
  if (frame.est_pose) drawPose(frame.est_pose, "#facc15");
  drawPose(frame.true_pose, "#38bdf8");
}}
function fit(panel) {{
  const poses = panel.data.frames.map(frame => frame.true_pose);
  const xs = poses.map(pose => pose[0]);
  const zs = poses.map(pose => pose[1]);
  const minX = Math.min(...xs) - 1.2, maxX = Math.max(...xs) + 1.2;
  const minZ = Math.min(...zs) - 1.2, maxZ = Math.max(...zs) + 1.2;
  panel.cam = {{
    cx: (minX + maxX) / 2,
    cz: (minZ + maxZ) / 2,
    scale: Math.min(panel.canvas.width / Math.max(1, maxX - minX), panel.canvas.height / Math.max(1, maxZ - minZ)),
  }};
}}
function loadTrial(trial) {{
  for (const panel of panels) {{
    panel.data = null;
    panel.slider.disabled = true;
    const previous = document.getElementById("panel-" + panel.system);
    if (previous) previous.remove();
    draw(panel);
    if (!TRIAL_PANELS[trial].includes(panel.system)) continue;
    const script = document.createElement("script");
    script.id = "panel-" + panel.system;
    script.src = `${{panel.system}}/${{trial}}.js?t=${{Date.now()}}`;
    script.onload = () => {{
      if (!script.isConnected) return;
      panel.data = window.SPEC_PANELS[panel.system];
      delete window.SPEC_PANELS[panel.system];
      panel.slider.max = String(panel.data.frames.length - 1);
      panel.slider.value = String(panel.data.frames.findIndex(frame => frame.decision === panel.data.grade.decision));
      panel.slider.disabled = false;
      prepare(panel);
      fit(panel);
      draw(panel);
    }};
    document.body.appendChild(script);
  }}
}}
document.getElementById("trial").onchange = event => loadTrial(event.target.value);
for (const panel of panels) panel.slider.oninput = () => draw(panel);
const trialSelect = document.getElementById("trial");
if (trialSelect.value) loadTrial(trialSelect.value);
</script>
</body>
</html>
"""
