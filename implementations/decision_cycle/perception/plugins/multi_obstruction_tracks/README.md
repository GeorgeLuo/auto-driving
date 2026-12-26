# Multi-obstruction tracks

[`multi_obstruction_tracks`](plugin.py) detects rectangular contours in the
front camera image. `floor_cutoff_y` sets a fixed image row. The detector
works independently of the floor plugins.

The [tracker](../../shared/obstructions/tracker.py) associates boxes across
frames and emits `obstacle` records with `track_id`, `association_score`,
`shape_support` and `flow_support`. These describe image regions. A track
ID alone cannot establish object identity or depth.

## Reading track events

- `new`, `matched` and `reacquired` indicate a current detection.
- `predicted` uses optical flow and `held` reuses the previous box. The
  `minimum_output_confidence` threshold applies only to these two events.
- Lost IDs appear in the `association` measurements. The
  [catalog](../../catalog.json) sets the limits for misses and reacquisition.

Track records, the previous grayscale frame and the next ID live at
`perception.multi_obstruction_tracks.history`. Changing this plugin or an
earlier one clears its history. The `obstruction_observer` preset runs it
after `frame` and `floor_plane` with its own settings.

If a host saved the retired `obstruction_tracks` plugin, replace it on the
running host and [save the new selection](../../../../../README.md#changing-plugins)
before updating. An update fails if a saved ID is missing from the catalog.
