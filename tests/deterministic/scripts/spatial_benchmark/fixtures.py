"""A rectangular synthetic map with a narrow obstruction in the camera's view."""

from scripts.spatial_benchmark.simulator import SimPose
from scripts.spatial_benchmark.truth import Scene, Trajectory


def trajectory_with_box() -> Trajectory:
    document = {
        "fps": 20,
        "map": {
            "columns": 8,
            "rows": 6,
            "obstacles": [
                {"x": 1.5, "z": 0, "width": 0.1, "depth": 0.7, "height": 1.0, "rotationRadians": 0, "boundary": False},
            ],
        },
        "vehicle": {"radius": 0.18, "speedUnitsPerFrame": 0.1, "wheelbase": 0.4, "maxSteeringAngleRadians": 0.6},
        "camera": {"verticalFovDegrees": 60, "height": 0.2, "pitchDownRadians": 0.2, "barrelDistortion": 0},
    }
    return Trajectory(Scene.from_map(document), SimPose(0, 0, 0, 0))
