# Vehicle dynamics

[`vehicle_dynamics`](plugin.py) estimates motion from consecutive front
camera frames. It requires shared memory and keeps the previous frame and
learned responses at `perception.vehicle_dynamics.history`. The first
frame starts the history. Camera measurements also work in manual and
observe-only modes.

## Reading the signals

- `visual_yaw_rate_rad_s` estimates yaw. Positive yaw and positive steering
  point right. `motion_blocked` flags a stall under throttle. `motion_impeded`
  also covers unexpectedly slow or reversed turns and weak or reversed
  expansion during near-straight driving.
- `turn_response_available` indicates a learned response to steering and
  throttle. For a predicted yaw magnitude of at least 0.40 rad/s,
  `motion_ratio` on the yaw signal compares observed and predicted yaw.
- `visual_expansion_rate_per_s` estimates longitudinal motion from tracked
  points. `motion_direction` can be `forward`, `reverse`, `stationary` or
  `unknown`. `throttle_sign` reports `normal`, `inverted` or `unknown` polarity.

## Learning from applied controls

Learning needs confident visual motion and continuous autonomous controls
in `action.control_applications` across both captures and the preceding
`command_settle_ms`. Steering can vary by up to 0.12 and throttle by up to
0.15 in one direction. The average weights each command by time between the
captures. A stall prevents turn learning. Straight driving can still inform
throttle polarity.

Inspect `measurements["vehicle_dynamics"]` for `interval_control` and
`control_recorded`. A [vehicle profile](../../../shared/vehicle_profile.py)
overrides the [catalog](../../catalog.json) camera field of view and barrel
distortion. `contrast_normalize` enables CLAHE on dark frames.
