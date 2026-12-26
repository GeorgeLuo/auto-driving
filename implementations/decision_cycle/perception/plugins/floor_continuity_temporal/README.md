# Temporal floor continuity

[`floor_continuity_temporal`](plugin.py) runs the
[floor continuity detector](../floor_continuity/README.md) and emits at most
one `floor_boundary` per frame. It scores overlap, distance and confidence
to associate a new detection with the previous box, then smooths the box.

On a miss, the plugin can keep the previous box for up to `max_hold_frames`.
Confidence falls by a factor of `held_confidence_decay` per missed frame.
Read `held` on the `temporal_floor_boundary_available` signal to tell whether
a box came from an earlier frame. See the [catalog](../../catalog.json)
for the association weights and hold settings.

The plugin requires shared memory. It stores the box, confidence, age and
miss count at `perception.floor_continuity_temporal.history`. Reset or a
missing feed clears that history.

Replay a sequence in filename order to see the effect of smoothing.

```sh
./cli/automa plugins inspect perception path/to/frames --plugin floor_continuity_temporal
```
