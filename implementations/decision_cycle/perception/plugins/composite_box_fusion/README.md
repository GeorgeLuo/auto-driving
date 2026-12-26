# Composite box fusion

[`composite_box_fusion`](plugin.py) combines edge contours, partial faces,
color regions and floor boundaries from a camera frame. Lines and corner
junctions can support a candidate but cannot create one alone.

[`geometry.py`](geometry.py) groups proposals and compares bounding boxes
for each cluster. `geometry_selector` chooses which boxes go to the
[multi-obstruction tracker](../multi_obstruction_tracks/README.md).
The [`object_separated_fusion` preset](../../catalog.json) enables
`object_separated_geometry` to split nearby objects.

The plugin emits `obstacle` records and `multi_obstruction_tracks_available`.
It keeps its own history at `perception.composite_box_fusion.history`.
Selecting `multi_obstruction_tracks` alongside it runs a second detector
and emits both sets of tracks.

## Optional geometry comparison

The plugin checks `cache/` for a matching comparison first. On a cache miss
with `jev_enabled` and either `JEV_API_KEY` or `TYPESAFE_API_KEY` set, it
sends the frame ID, proposal geometry and selector choices to `jev_api_url`.
The [request](geometry.py) excludes camera pixels. Set `jev_enabled` to
`false` to prevent network calls. Comparison results are diagnostic and
leave the selected tracking boxes unchanged.
