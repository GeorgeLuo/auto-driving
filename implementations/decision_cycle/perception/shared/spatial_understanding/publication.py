"""How perception hands the models' output to memory.

The column prior travels as ordinary evidence: ``boundary_evidence`` turns it
into one ``column_boundary`` thing per bearing plus a ``perspective_field``
signal, which a plugin returns from ``perceive``. The observation step carries
them into ``observation.current``, where ``read_boundary_prior`` reads them
back. Feature tracks are bulky and image-space, so the tracking plugin writes
them to ``FEATURE_TRACKS`` instead.
"""

from __future__ import annotations

import math
from dataclasses import asdict
from typing import cast

from autonomy.decision_cycle.observation.values import Observation
from autonomy.decision_cycle.perception.evidence.values import (
    PerceivedThing,
    PerceptionEvidenceBatch,
    PerceptionSignal,
    ViewLocation,
)
from implementations.decision_cycle.perception.shared.spatial_understanding.values import (
    BoundaryPrior,
    ColumnPrior,
    FeatureTracks,
)
from implementations.decision_cycle.shared.publication import Publication

FEATURE_TRACKS = Publication("perception.feature_tracks", FeatureTracks)
COLUMN_KIND = "column_boundary"
PERSPECTIVE_SIGNAL = "perspective_field"


def boundary_evidence(prior: BoundaryPrior, plugin_id: str) -> PerceptionEvidenceBatch:
    """The prior as the evidence a perception plugin returns."""
    things = tuple(
        PerceivedThing(
            thing_id=f"column:{index}",
            kind=COLUMN_KIND,
            label="floor departure",
            location=ViewLocation(frame="bearing", zone=f"column:{index}"),
            confidence=None if column.abstain else 1.0 / (1.0 + math.exp(-column.stop)),
            properties=asdict(column),
            source_plugin_id=plugin_id,
        )
        for index, column in enumerate(prior.columns)
    )
    field = PerceptionSignal(
        signal_id=PERSPECTIVE_SIGNAL,
        value=prior.optics_epoch,
        properties={"up": prior.up, "latitude": prior.latitude},
        source_plugin_id=plugin_id,
    )
    return PerceptionEvidenceBatch(signals=(field,), things=things)


def read_boundary_prior(observation: Observation | None) -> BoundaryPrior | None:
    """The column prior an observation carries, or None when it carries none."""
    if observation is None:
        return None
    field = next((signal for signal in observation.signals if signal.signal_id == PERSPECTIVE_SIGNAL), None)
    if field is None:
        return None
    return BoundaryPrior(
        columns=tuple(
            ColumnPrior(**dict(thing.properties)) for thing in observation.things if thing.kind == COLUMN_KIND
        ),
        up=cast(tuple[float, ...], field.properties["up"]),  # evidence stores arrays as tuples
        latitude=cast(tuple[float, ...], field.properties["latitude"]),
        optics_epoch=cast(int, field.value),
    )
