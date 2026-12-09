"""How the seam plugin folds the understanding publications into the spatial contract.

The seam plugin runs last in memory: it reads ``CONTACTS``, ``CALIBRATION``,
``SLAM`` and ``CLEARANCE_SCALE`` and writes ``SEAM``. Each producer fills its
own parts of the contract. A producer that has not published yet leaves its
parts unknown, so strategy reads a valid contract from the first tick.
"""

from __future__ import annotations

from dataclasses import replace

from implementations.decision_cycle.memory.shared.spatial_contract.values import ClearanceEnvelope, SpatialContract
from implementations.decision_cycle.memory.shared.spatial_understanding.values import (
    Calibration,
    ClearanceScale,
    Contacts,
    SlamEstimate,
)


def compose_spatial_contract(
    *, frame_index: int, timestamp_ms: int,
    contacts: Contacts | None, calibration: Calibration | None,
    slam: SlamEstimate | None, clearance: ClearanceScale | None,
) -> SpatialContract:
    contract = SpatialContract(frame_index=frame_index, timestamp_ms=timestamp_ms)
    if contacts is not None:
        contract = replace(contract, contact_events=contacts.events, progress=contacts.progress, risk=contacts.risk)
    if calibration is not None:
        flags = replace(contract.flags, cold_optics=calibration.cold_optics, unexcited_axes=calibration.unexcited_axes)
        contract = replace(
            contract, kinematics=calibration.kinematics, flags=flags, needs=contract.needs + calibration.needs,
        )
    if slam is not None:
        flags = replace(contract.flags, aperture_limited=slam.aperture_limited)
        contract = replace(
            contract, graph=slam.graph, envelope=_calibrated(slam.envelope, clearance), origin_fix=slam.origin_fix,
            envelope_pose=slam.envelope_pose, flags=flags, needs=contract.needs + slam.needs,
        )
    return contract


def _calibrated(envelope: ClearanceEnvelope, clearance: ClearanceScale | None) -> ClearanceEnvelope:
    """Apply the conformal quantile, so strategy never plans on an unscaled sigma."""
    if clearance is None:
        return envelope
    sigma = tuple(clearance.quantile * value for value in envelope.sigma)
    return replace(envelope, sigma=sigma, sigma_scale=clearance.quantile)
