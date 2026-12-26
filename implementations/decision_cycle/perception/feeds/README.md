# Perception feeds

A feed converts a sensor reading into a typed input. In
[`camera.py`](camera.py), `FRONT_CAMERA_RGB_INPUT` declares the front camera
feed under the local name `frame`. Its provider returns a `CameraFrame` with
an RGB array of `uint8` pixels.

## Adding a feed

1. Define the input type, provider and a helper that builds a
   [`PerceptionPluginInput`](../../../../autonomy/decision_cycle/perception/feeds/interface.py)
   with the local name, shared feed ID and provider spec.
2. Read the sensor through `request.sensor(sensor_id)`. Raise
   `PerceptionFeedUnavailable` for missing or incompatible data.
3. Add the input to each consumer's `contract.inputs`. All consumers of the
   same feed ID must use the same provider. The [request](../../../../autonomy/decision_cycle/perception/feeds/context.py)
   shares the resolved value or unavailability across that frame.
4. Test the feed alongside the [camera tests](../../../../tests/deterministic/implementations/decision_cycle/perception/test_camera_feed.py).
