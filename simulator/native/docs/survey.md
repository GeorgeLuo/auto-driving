# Discovered floor in the lab HUD

The survey uses a **virtual planar range scan and ideal vehicle pose**.
It measures what the simulated scan has reached so far. The lab can
display the true layout and driven trail separately. Neither supplies
cells to the survey. The survey uses no camera pixels, supplies no
autonomy inputs and has no effect on vehicle motion.

## What a scan measures

At spawn and about ten times per simulated second (every six steps at
60 Hz), the lab samples 121 rays from the vehicle center. They span
90° about the forward heading in 0.75° increments. Each stops at the
first intersection with a rotated box, a circular footprint or the map
perimeter, up to 3 Chase world units away. One unit is roughly a metre.

The scan measures unexpanded footprints. A box uses its width and depth.
A [Switchyard post](../assets/objects/slalom.json) returns the first
intersection with its 0.19 U radius foot. The separate
[vehicle clearance](rc.md#round-posts-and-clearance) never inflates the scan.
The scan includes only structural parts that overlap the car's vertical
range at the sample pose. Thus a beam can pass below a desk and still
hit its far leg. Raising the camera or pitching on a ramp can change that
range. A wall returns at its near face, including walls marked `boundary`.
The map limit lies at half the columns and rows on either side of the
origin. A miss ends at maximum range. Texture and lighting have no effect.

This is a horizontal projection of selected solids at the **current**
height. It does not predict a later height change, test a full chassis
sweep or reconstruct a map from camera images.

## Reading the grid

The grid starts entirely unknown. It covers a fixed 240 × 240 square
of cells, each 0.05 world units on a side. Both axes span `[-6, 6)`,
independent of the room dimensions. North is −z and east is +x.
Evidence outside this window is discarded.

| Cell | Evidence |
| --- | --- |
| Unknown | No beam has crossed the cell or returned there. Space behind a blocker stays unknown until seen from another direction. |
| Free | A beam crossed part of this cell on its way to a return or the range limit. |
| Hit | At least one beam returned in this cell. A hit takes precedence over other rays in this scan. |

The survey keeps earlier observations and never fills gaps between
rays. Thin objects can fall between rays. A cell can contain both
floor and an obstacle edge. **Free area** counts each currently free
cell once at 0.0025 square world units per cell. It can decrease when a
later hit replaces a free cell. This estimate gives neither a coverage
percentage nor a guarantee of vehicle clearance. It assumes noiseless ranges
and exact registration at each sample.

In static scenes, returns persist until reset. When tracking [movable
objects](object-motion.md), the lab passes `refresh_hits=true` to
`observe`. A later beam crossing an old return can then mark the cell
free. Moving an object out of sight leaves the old reading in place until
another scan reaches it.

## Using and checking the survey

Keep one [`sim::lab::Survey`](../src/lab/survey.hpp) per run and call
the height-aware overload at each sample.

```cpp
const auto& map = *world.configuration.map;
survey.observe(map, world.pose, sim::body_band(world.pose, world.configuration.vehicle, map));
```

The two-argument overload uses a fixed 0 to 0.18 U reference band.
Use `origin()` with the latest `fan()` endpoints so the rays stay
anchored to their measurement pose between scans. Read
`cells()[row * Survey::side + column]` in north-to-south order, use
`Survey::center(column, row)` for world coordinates, or query
`cell(position)` directly. Call `reset()` on a new run or map.

At [default spawn](../maps/chaser-depth-obstacles.json) the center beam
hits the middle block at z ≈ 0.3955. The cell at (0, 2) is free and the
one at (0, 0.2) is still unknown. Run the [survey tests](../tests/survey.cpp)
from the repository root after [configuring the native build](../README.md#build-and-run).

```sh
cmake --build simulator/native/build --target native_sim_survey
ctest --test-dir simulator/native/build -R '^native_sim_survey$' --output-on-failure
```
