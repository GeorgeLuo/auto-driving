# Perception shared library

Plain code: functions, plus the working types they return. Code belongs here
when more than one plugin, a memory plugin, or a tool needs it.

## Topics

| Topic | Holds |
|---|---|
| `features/` | Feature-point matching across frames, and motion fits over a sequence. |
| `floor/` | Bottom-up column scans shared by floor-boundary plugins. |
| `image/` | Whole-frame image operations: contrast, frame analysis. |
| `landmarks/` | Landmark distance estimates. |
| `motion/` | Scene motion between frames. |
| `obstructions/` | Box geometry (clamping, zones, center distance) and the obstruction track associator. |
| `regions/` | Color-region detection. |
| `serialization/` | Canonical JSON for digests and payloads, and the field readers plugins use to restore history from shared memory. |
| `spatial_understanding/` | The models behind the spatial contract, as providers perception plugins host: per-bearing floor-departure priors and feature tracks (`values.py`, `providers.py`), and how their output reaches memory (`publication.py`). |

## Rules

- Organize by topic, two levels deep: `shared/<topic>/<module>.py`. Add a new
  topic folder rather than nesting deeper.
- Code here is never a plugin, is never resolved by the framework, and never
  reads the sensor frame. Callers pass it arrays and values.
