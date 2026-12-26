# Perception

Perception plugins turn [sensor feeds](feeds/README.md) into signals,
things and measurements. They run in selection order. A plugin can use
things an earlier plugin emitted in the same frame.

The default `lightweight_observer` preset runs
[`frame`](plugins/frame/plugin.py) for image dimensions and light statistics,
then [`floor_plane`](plugins/floor_plane/plugin.py) for visible floor and
its boundaries. Both use the front camera.

## Choosing a plugin

The [catalog](catalog.json) lists the ordered plugins and settings for each
preset. Some presets change the settings as well as the selection. For
example, `capture_floor` raises the width and confidence thresholds for
[`floor_continuity`](plugins/floor_continuity/README.md). Selecting that
plugin by name alone uses its defaults.

- For one smoothed floor boundary across frames, use
  [temporal floor continuity](plugins/floor_continuity_temporal/README.md).
- For image regions, start with [color components](plugins/classical_regions/README.md).
  To track boxes across frames, compare [contour tracking](plugins/multi_obstruction_tracks/README.md)
  with [composite box fusion](plugins/composite_box_fusion/README.md).
- For visual motion and response to applied controls, see
  [vehicle dynamics](plugins/vehicle_dynamics/README.md).

See [Writing a perception plugin](plugins/README.md) for the input and
output contracts, [shared code](shared/README.md) for reusable image
processing and [Changing plugins](../../../README.md#changing-plugins)
for host selections.
