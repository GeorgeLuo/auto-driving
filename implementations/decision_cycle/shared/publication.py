"""A typed step publication: one shared-memory key and the value it holds.

A step publication is a ``<step>.<name>`` key. Any plugin of that step may
write it, and the runner rejects a write from any other step. Declare one next
to the value type it carries, in the producing step's ``shared/`` topic::

    CALIBRATION = Publication("memory.calibration", Calibration)

    CALIBRATION.write(context.shared_memory, calibration)  # producer
    calibration = CALIBRATION.read(context.shared_memory)  # any later reader

Readers get None until the producer first writes. A reader in an earlier step,
or an earlier plugin of the same step, sees the previous tick's value.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Generic, TypeVar

from autonomy.shared_memory import SharedMemory

ValueT = TypeVar("ValueT")


@dataclass(frozen=True)
class Publication(Generic[ValueT]):
    key: str
    value_type: type[ValueT]

    def read(self, shared_memory: SharedMemory | None) -> ValueT | None:
        """The published value, or None when the key holds no value of this type."""
        value = None if shared_memory is None else shared_memory.get(self.key)
        return value if isinstance(value, self.value_type) else None

    def write(self, shared_memory: SharedMemory, value: ValueT) -> None:
        """Replace the published value. Publish frozen values: readers share the object."""
        shared_memory[self.key] = value
