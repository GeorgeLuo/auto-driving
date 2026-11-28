"""Declared physical vehicle/camera profile for minimal-prior collections.

Every kept physical prior lives here as a single structured config object.
Removed factors are not declared here — they are learned online or derived.
"""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass

from autonomy.fields import require_number


@dataclass(frozen=True)
class VehicleProfile:
    """Minimal physical measurements of the car and camera (measurable with a ruler / spec sheet)."""

    camera_height_m: float = 0.09
    camera_vertical_fov_deg: float = 82.0
    camera_barrel_distortion: float = 0.30
    camera_pitch_rad: float | None = None

    @classmethod
    def from_mapping(cls, raw: Mapping[str, object] | None) -> VehicleProfile:
        if not raw:
            return cls()

        def number(key: str, default: float) -> float:
            return require_number(raw.get(key, default), field_name=key)

        raw_pitch = raw.get("camera_pitch_rad")
        return cls(
            camera_height_m=number("camera_height_m", cls.camera_height_m),
            camera_vertical_fov_deg=number("camera_vertical_fov_deg", cls.camera_vertical_fov_deg),
            camera_barrel_distortion=number("camera_barrel_distortion", cls.camera_barrel_distortion),
            camera_pitch_rad=None if raw_pitch is None else require_number(raw_pitch, field_name="camera_pitch_rad"),
        )

    def to_dict(self) -> dict[str, float | None]:
        return {
            "camera_height_m": self.camera_height_m,
            "camera_vertical_fov_deg": self.camera_vertical_fov_deg,
            "camera_barrel_distortion": self.camera_barrel_distortion,
            "camera_pitch_rad": self.camera_pitch_rad,
        }
