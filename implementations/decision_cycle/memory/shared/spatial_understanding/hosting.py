"""Hosting an understanding provider in a memory plugin.

A host subclass names its ``plugin_id``, its ``contract``, the publication it
writes, and the publications its provider reads by keyword. The host keeps the
provider's state and the time of its last update under
``memory.<plugin_id>.state``, so the provider sees the applied controls since
then. Construct a host with its provider::

    TopometricSlam(provider=MySlam(...))
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import ClassVar

from autonomy.decision_cycle.context import DecisionFrameContext
from autonomy.decision_cycle.memory.plugin import MemoryPluginContract
from implementations.decision_cycle.memory.shared.spatial_understanding.inputs import read_understanding_inputs
from implementations.decision_cycle.shared.publication import Publication


@dataclass(frozen=True)
class HostedState:
    provider_state: object
    updated_at_ms: int


class ProviderHost:
    plugin_id: ClassVar[str]
    contract: ClassVar[MemoryPluginContract]
    publication: ClassVar[Publication]
    reads: ClassVar[tuple[tuple[str, Publication], ...]] = ()

    def __init__(self, *, provider: object) -> None:
        self.provider = provider

    def update(self, context: DecisionFrameContext) -> None:
        shared_memory = context.shared_memory
        if shared_memory is None:
            return
        key = f"memory.{self.plugin_id}.state"
        held = shared_memory.get(key)
        held = held if isinstance(held, HostedState) else None
        since_ms = context.timestamp_ms if held is None else held.updated_at_ms
        inputs = read_understanding_inputs(context, since_ms=since_ms)
        reads = {name: publication.read(shared_memory) for name, publication in self.reads}
        state, value = self.provider.update(None if held is None else held.provider_state, inputs, **reads)
        shared_memory[key] = HostedState(state, context.timestamp_ms)
        self.publication.write(shared_memory, value)
