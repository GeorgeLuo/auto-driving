# Floor continuity

[`floor_continuity`](plugin.py) estimates visible floor in one camera frame.
The [model](model.py) starts with lower-center floor samples and follows
connected pixels with compatible color and texture. It finds the first
sustained interruption in each column and groups nearby hits into
`floor_boundary` records. Shadows and surface changes can also produce
boundaries.

The [catalog](../../catalog.json) sets a working width of up to 320 pixels.
The model preserves the aspect ratio. `center_support_x0` and
`center_support_x1` bound the band used to measure central floor support.

## Comparing detections

Inspect one image or a directory of frames. The `capture_floor` preset
requires a boundary to span at least 3% of the image width and have at
least 0.70 confidence. Compare it with the plugin defaults on the same
images.

```sh
./cli/automa plugins inspect perception path/to/frames --plugin floor_continuity
./cli/automa plugins inspect perception path/to/frames --preset capture_floor
```

To replace `floor_plane` on a [Chase host](../../../../../README.md#chase-simulator)
running the default perception selection, keep `frame` armed.

```sh
./cli/automa plugins arm --host-name chase --name perception/floor_continuity
./cli/automa plugins disarm --host-name chase --name perception/floor_plane
```

The [archived comparison](../../../../../docs/synthesis/piracer-physical-perception-strategies.md#implementation-checkpoint-simulator-and-archived-pi-frames)
covers simulator and Pi images processed on a development machine. It
does not establish onboard performance or safe traversability.
