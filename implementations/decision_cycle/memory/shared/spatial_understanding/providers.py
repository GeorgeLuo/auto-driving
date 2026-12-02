"""The understanding estimators, as providers memory plugins call.

Each provider is an update: the previous ``state`` and this tick's inputs in,
the next state and one published value out. A provider holds configuration
only. Its hosting memory plugin keeps ``state`` under its own key,
``memory.<plugin_id>.<name>``, and writes the value to the provider's
publication. Select the hosting plugins in this order, so that each reads what
the one before it wrote this tick: contacts, calibration, SLAM, clearance
scale, and last the seam plugin.
"""

from __future__ import annotations

from typing import Protocol, TypeVar

from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import UnderstandingInputs
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)

StateT = TypeVar("StateT")


class ContactProvider(Protocol[StateT]):
    """Contact, stall and wedge detection from commanded against observed motion."""

    def update(
        self, state: StateT | None, inputs: UnderstandingInputs, *,
        calibration: Calibration | None, slam: SlamEstimate | None,
    ) -> tuple[StateT, Contacts]:
        """``calibration`` and ``slam`` are the previous tick's: suspects are confirmed against them."""


class CalibrationProvider(Protocol[StateT]):
    """Self-calibration of the camera's optics and the body's actuation."""

    def update(
        self, state: StateT | None, inputs: UnderstandingInputs, *, contacts: Contacts,
    ) -> tuple[StateT, Calibration]:
        """``contacts`` is this tick's: a contact inflates the fast state and freezes the optics."""


class SlamProvider(Protocol[StateT]):
    """Topometric SLAM: flat-versus-3D arbitration, places, loop closure and the envelope."""

    def update(
        self, state: StateT | None, inputs: UnderstandingInputs, *,
        calibration: Calibration, contacts: Contacts, clearance: ClearanceScale | None,
    ) -> tuple[StateT, SlamEstimate]:
        """``clearance`` is the previous tick's. Only confirmed contacts enter the map."""


class ClearanceScaleProvider(Protocol[StateT]):
    """Online conformal recalibration of the envelope's sigma."""

    def update(
        self, state: StateT | None, inputs: UnderstandingInputs, *, slam: SlamEstimate, contacts: Contacts,
    ) -> tuple[StateT, ClearanceScale]:
        """Labels come from parallax verification, traversal and confirmed contacts."""
