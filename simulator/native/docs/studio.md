# Drive the studio

Choose **Studio** in [Chase Lab](lab.md) or use [the studio map](../maps/studio.json)
with the native simulator. The scene models a 7.6 × 7.0 unit live/work room.
One unit represents roughly a metre. The forward camera starts 0.206 units
above the floor, facing a pair of high-tops and a loose ball. Drive north toward
the work desk, then turn west for the daylight through the steel casements
or east for the reading area. The center is clear for a circular tour.
The optional raised floor fits the straight path from spawn.

The studio is an original, synthetic layout. Dimensions, lens and lights
are authored estimates. The RC camera, observer cameras and collision
model use the same world axes. Thin decorations such as the rug are
visual only. The desk, chairs and low furniture use
[structural solids](rc.md#round-posts-and-clearance). The car can pass
beneath the desk between its supports. The lower bench blocks the
Studio camera rig. The ball and shoes are stationary. Rendering never
changes vehicle motion.

## Reproduce a view

From the repository root with the [native build](../README.md#build-and-run)
configured, render every tenth step of a 160-step tour at 60 simulation Hz.

```sh
cmake --build simulator/native/build --target native-sim-tour native_sim_studio
ctest --test-dir simulator/native/build -R '^native_sim_studio$' -V
AUTOMA_NATIVE_RENDER_WORKERS=4 simulator/native/build/native-sim-tour simulator/native/maps/studio.json \
  simulator/native/build/studio-tour 160 10 0.742 320 240
```

The tour uses the authored circle start, separate from the driving spawn.
Its time per frame covers the renderer, excluding camera resampling, JPEG
and file I/O. Three consecutive runs of the command above in a four-CPU
Linux Release build averaged 20.96, 21.80 and 21.55 ms per rendered frame.
Those are local timings. Machine load and view direction affect throughput.
Use identical poses, dimensions and worker counts for comparisons.

## Measure the lighting

A warm desk lamp and two floor lamps complement a cool local source by
the window. A directional source projects the window bars and other
occluders onto the floor. To isolate the local lights, remove only
`map.light.points` in a copy of the map. For the lab's simplified view,
also set each directional `shadowStrength` to zero. Keep the pose,
materials and camera settings fixed. Luminous surfaces retain their
appearance in both views, and contact shading remains enabled.

At spawn, [the studio test](../tests/studio.cpp) compares the 160 × 120
RGB camera images before JPEG encoding. Removing only the local lights
changed channel values by about 8.95 on average (mean absolute difference,
0–255 scale). At 640 × 480, the following single-frame comparisons used the
same pose and lens. Each change starts from the full authored lighting.

| Change | Mean absolute channel difference |
| --- | ---: |
| Remove point lights | 8.98 |
| Remove point lights and directional shadows | 14.48 |
| Disable only local shadowing | 4.22 |
| Set local shadow softness to zero | 0.90 |
| Set contact strength to zero | 0.24 |

These numbers describe the effect of each setting in this view. Occlusion
is spatially localized, so a full-image mean can understate a large change
near a chair leg or light source. They do not establish agreement with a
physical camera or measured illuminance.

## Author lights and materials

The `ambient` and `directionals` form of `map.light` accepts an optional
`points` array of up to eight local lights. An entry can look like this.

```json
{
  "position": {"x": 1.8, "y": 1.3, "z": -1.2},
  "color": [255, 169, 93],
  "intensity": 2.5,
  "range": 3.2,
  "shadowStrength": 0.95,
  "shadowSoftness": 0.06
}
```

| Field | Units and limits | Default |
| --- | --- | --- |
| `position` | World units, x and z from −1000 to 1000, y from 0 to 1000 with +Y up | Required |
| `color` | Three integer RGB channels from 0 to 255 | White |
| `intensity` | Relative gain from 0 to 16 | 1 |
| `range` | Cutoff distance from 0.01 to 100 world units | 4 |
| `shadowStrength` | Fraction of the direct contribution lost in complete shadow, 0 to 1 | 1 |
| `shadowSoftness` | Half-width of a horizontal square emitter, 0 to 1 world units | 0 |

For distance `d` below range `R`, the direct gain is
`intensity × (1 − (d/R)^4)^2 / (1 + d²)`. It reaches zero smoothly at
the cutoff. Diffuse lighting uses the cosine to the surface normal.
A finite ray to the emitter tests actual visual geometry. Positive softness
uses four fixed corner rays, so a penumbra can show distinct bands.
`map.light.contactStrength` (0–1, default 0) reduces ambient light on the
floor and low rugs near the bases of visual primitives. This approximation
uses projected boxes and ellipses, skips triangle meshes and turns off if
the projection exceeds its bounded grid. It approximates local contact
without tracing indirect light.

[Named materials](../assets/materials.json) can use seeded `oak`, `brick`,
`plaster` and `kilim` textures. Optional `specular` (0–1) adds a local
highlight. Positive `emission` (0–4) scales a surface's own color and
excludes it from casting shadows. Pair a luminous shade with a point light
to illuminate its surroundings. Both properties default to zero.
A box visual's optional `edgeRadius` smooths shading normals up to half
its smallest dimension. Its silhouette and collision footprint stay fixed.

The [software renderer](../src/render/software/renderer.cpp) bins bounds
by direction from the eye and each light sample, then intersects candidate
geometry exactly. Dense overlapping bounds fall back to the scene hierarchy.
Results are deterministic for a given build and inputs. Fine texture and
subpixel silhouettes can alias, and bright channels can clip in the camera.
