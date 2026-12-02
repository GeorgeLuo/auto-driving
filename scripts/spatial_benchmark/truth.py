"""Simulator truth for one trial: the scene, the trajectory, and conversions to action-time.

World coordinates are the simulator's metres with y up. A world heading is
``atan2(directionZ, directionX)``, which grows clockwise seen from above. The
spatial contract instead uses the frame of place 0: x along the spawn heading,
z to its left, angles counterclockwise, distances in action-seconds (metres
over the speed at full throttle).
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field
from typing import Any

from scripts.spatial_benchmark.simulator import SimPose

CONTACT_TRAVEL_RATIO = 0.99  # the simulator is zero-slip: any shortfall is a swept contact


@dataclass(frozen=True)
class Box:
    """A floor-standing rectangle; only non-boundary boxes collide, but every box occludes."""

    x: float
    z: float
    width: float
    depth: float
    rotation: float
    collides: bool


@dataclass(frozen=True)
class Scene:
    columns: float
    rows: float
    boxes: tuple[Box, ...]
    radius: float  # the vehicle's collision radius, metres
    speed_per_frame: float  # metres per frame at full throttle
    fps: int
    wheelbase: float
    max_steering_angle: float
    vertical_fov: float  # radians
    camera_height: float
    camera_pitch: float
    barrel_distortion: float

    @classmethod
    def from_map(cls, document: dict[str, Any]) -> Scene:
        vehicle, camera, area = document["vehicle"], document["camera"], document["map"]
        if area.get("instances"):
            raise ValueError("maps with asset instances are not supported; their footprints live in asset files")
        return cls(
            columns=float(area["columns"]), rows=float(area["rows"]),
            boxes=tuple(
                Box(float(item["x"]), float(item["z"]), float(item["width"]), float(item["depth"]),
                    float(item["rotationRadians"]), not item["boundary"])
                for item in area["obstacles"]
            ),
            radius=float(vehicle["radius"]), speed_per_frame=float(vehicle["speedUnitsPerFrame"]),
            fps=int(document["fps"]),
            wheelbase=float(vehicle["wheelbase"]),
            max_steering_angle=float(vehicle["maxSteeringAngleRadians"]),
            vertical_fov=math.radians(float(camera["verticalFovDegrees"])),
            camera_height=float(camera["height"]), camera_pitch=float(camera["pitchDownRadians"]),
            barrel_distortion=float(camera["barrelDistortion"]),
        )

    @property
    def full_speed(self) -> float:
        """Metres per second at full throttle: one action-second of travel."""
        return self.speed_per_frame * self.fps

    @property
    def turn_radius(self) -> float:
        """Metres at full lock."""
        return self.wheelbase / math.tan(self.max_steering_angle)

    def curvature(self, steering: float) -> float:
        """Counterclockwise yaw per action-second for a harness steering command."""
        return -self.full_speed / self.wheelbase * math.tan(steering * self.max_steering_angle)

    def action_seconds(self, metres: float) -> float:
        return metres / self.full_speed

    @property
    def horizontal_fov(self) -> float:
        """The 4:3 capture's horizontal field of view."""
        return 2.0 * math.atan(math.tan(self.vertical_fov / 2.0) * 4.0 / 3.0)


@dataclass(frozen=True)
class TruthFrame:
    pose: SimPose
    throttle: float  # the command in force over the frame that ended at this pose
    steering: float
    contact: bool  # the vehicle travelled less than commanded: its footprint met an obstacle


@dataclass
class Trajectory:
    """Every frame of one trial, appended by the runner and read by the oracle providers."""

    scene: Scene
    origin: SimPose
    frames: list[TruthFrame] = field(default_factory=list)

    def __post_init__(self) -> None:
        if not self.frames:
            self.frames.append(TruthFrame(self.origin, 0.0, 0.0, False))

    @property
    def latest(self) -> TruthFrame:
        return self.frames[-1]

    def record(self, pose: SimPose, throttle: float, steering: float) -> TruthFrame:
        previous = self.latest.pose
        commanded = self.scene.speed_per_frame * abs(throttle)
        travelled = math.hypot(pose.x - previous.x, pose.z - previous.z)
        frame = TruthFrame(pose, throttle, steering, commanded > 0 and travelled < CONTACT_TRAVEL_RATIO * commanded)
        self.frames.append(frame)
        return frame

    def relative(self, pose: SimPose) -> tuple[float, float, float]:
        """``pose`` in the frame of place 0: (x, z) in action-seconds and a counterclockwise heading."""
        return relative_pose(self.origin, pose, self.scene.full_speed)


def relative_pose(origin: SimPose, pose: SimPose, full_speed: float) -> tuple[float, float, float]:
    dx, dz = pose.x - origin.x, pose.z - origin.z
    forward = dx * math.cos(origin.heading) + dz * math.sin(origin.heading)
    left = dx * math.sin(origin.heading) - dz * math.cos(origin.heading)
    return forward / full_speed, left / full_speed, wrap(origin.heading - pose.heading)


def world_point(origin: SimPose, x: float, z: float, full_speed: float) -> tuple[float, float]:
    """A point of the frame of place 0, back in world metres."""
    forward, left = x * full_speed, z * full_speed
    return (origin.x + forward * math.cos(origin.heading) + left * math.sin(origin.heading),
            origin.z + forward * math.sin(origin.heading) - left * math.cos(origin.heading))


def body_bearing(pose: SimPose, x: float, z: float) -> float:
    """The counterclockwise bearing of world point (x, z) from the body's heading."""
    dx, dz = x - pose.x, z - pose.z
    forward = dx * math.cos(pose.heading) + dz * math.sin(pose.heading)
    left = dx * math.sin(pose.heading) - dz * math.cos(pose.heading)
    return math.atan2(left, forward)


def world_heading(pose: SimPose, bearing: float) -> float:
    """The world heading of a body-relative counterclockwise bearing."""
    return pose.heading - bearing


def wrap(angle: float) -> float:
    return math.remainder(angle, math.tau)


def contact_point(scene: Scene, pose: SimPose) -> tuple[float, float]:
    """The nearest point of any collision box or of the map's edge, in world metres."""
    candidates = [(math.copysign(scene.columns / 2, pose.x), pose.z), (pose.x, math.copysign(scene.rows / 2, pose.z))]
    for box in scene.boxes:
        if not box.collides:
            continue
        cos, sin = math.cos(box.rotation), math.sin(box.rotation)
        dx, dz = pose.x - box.x, pose.z - box.z
        local_x = min(max(dx * cos - dz * sin, -box.width / 2), box.width / 2)
        local_z = min(max(dx * sin + dz * cos, -box.depth / 2), box.depth / 2)
        candidates.append((box.x + local_x * cos + local_z * sin, box.z - local_x * sin + local_z * cos))
    return min(candidates, key=lambda point: math.hypot(point[0] - pose.x, point[1] - pose.z))


def contact_bearing_and_severity(scene: Scene, frame: TruthFrame) -> tuple[float, float]:
    """Where the touched obstacle lies from the body, and the closing speed as a fraction of full speed."""
    x, z = contact_point(scene, frame.pose)
    bearing = body_bearing(frame.pose, x, z)
    travel = 0.0 if frame.throttle >= 0 else math.pi
    return bearing, abs(frame.throttle) * max(0.0, math.cos(bearing - travel))
