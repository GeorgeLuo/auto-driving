"""Units for the values the spatial contract and its producers carry.

Navigation does not need metres. A camera of unknown height on a body of
unknown speed still observes ratios, so distance is action-time: seconds of
travel at nominal full throttle. A width is a multiple of the body's minimum
turn radius, which is itself measured in action-seconds. Each alias names its
unit in the annotation; nothing checks it at runtime.
"""

from __future__ import annotations

from typing import Annotated

ActionSeconds = Annotated[float, "seconds of travel at nominal full throttle"]
TurnRadii = Annotated[float, "multiples of the minimum turn radius"]
Radians = Annotated[float, "radians"]
RadiansPerActionSecond = Annotated[float, "radians per action-second"]
PerActionSecond = Annotated[float, "events per action-second travelled"]
Probability = Annotated[float, "probability from 0 to 1"]
LogOdds = Annotated[float, "log-odds"]
Nats = Annotated[float, "expected information in nats"]
Normalized = Annotated[float, "command fraction from -1 to 1"]
Ratio = Annotated[float, "dimensionless ratio"]
Pixels = Annotated[float, "image pixels, which never cross the spatial contract"]
Ticks = Annotated[int, "decision ticks"]
Milliseconds = Annotated[int, "host clock milliseconds"]
PoseCovariance = Annotated[tuple[float, ...], "row-major 3x3 covariance of (x, z, heading)"]
