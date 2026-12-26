# Writing a perception plugin

Put the class in `<plugin_id>/plugin.py`. Register it with a
`module.path:Class` spec in the [perception catalog](../catalog.json). Give it a unique `plugin_id`
within perception and a [`PerceptionPluginContract`](../../../../autonomy/decision_cycle/perception/plugin.py)
named `contract`. See [`frame`](frame/plugin.py) for a stateless example.

## Reading inputs and returning evidence

Implement `perceive(inputs)`. Declare [feeds](../feeds/README.md) in
`contract.inputs`. For example, declare `FRONT_CAMERA_RGB_INPUT` and read
the frame with `inputs.require("frame", CameraFrame)`.

`inputs.prior_things` contains the things earlier plugins emitted in this
frame. Treat them and their properties as read-only. The
[cardboard tracker](sim_cardboard_permanence/plugin.py) uses earlier
detections to produce new things.

Return a [`PerceptionEvidenceBatch`](../../../../autonomy/decision_cycle/perception/evidence/values.py)
with `PerceptionSignal` values, `PerceivedThing` values and any measurements.
The runner attributes the evidence to the selected plugin ID. It isolates
plugin errors so the other plugins can still run.

## Keeping history

Set `state_mode` to `pairwise` or `windowed` for a plugin that uses prior
frames. Set `memory_required=True` when the host map is required. Store
history under `perception.<plugin_id>.history` in `inputs.shared_memory`.
On reset, clear only the keys the plugin owns.

A missing feed makes the [runner](../../../../autonomy/decision_cycle/perception/runner.py)
skip the plugin and reset it if stateful. A reset failure here counts as a
plugin error for this frame. An explicit reset failure propagates.

Put reusable operations in [shared](../shared/README.md). Variants can
subclass a public plugin class. Keep private helpers local to their plugin.
