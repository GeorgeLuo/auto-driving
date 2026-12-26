# Memory

Memory plugins retain information across frames in the host's shared memory.
They run in selection order. Sensor data reaches them through the current
observation or a value perception published in the shared map.

## Retained evidence

The default `recency_ledger` preset runs
[`bounded_evidence`](plugins/bounded_evidence/plugin.py). It keeps recent
things and signals in a [bounded ledger](shared/README.md) and publishes
a tuple of retained records at `memory.evidence`. The
[obstruction proposal](../proposal/README.md) reads that tuple.
The [catalog](catalog.json) sets the age, record count and size limits.

## Applied controls

[`control_runs`](plugins/control_runs/plugin.py) tracks applied control
receipts separately. Arm it by name to append it to a collection's memory
plugins, as in the [policy example](../plan/README.md#following-a-policy).

Use [`read_control_runs`](../shared/control_runs.py) to read the last 40
runs, oldest first. `None` means the publication is absent. An empty tuple
means there are no recorded runs. The [policy cycler](../shared/policy.py)
uses this history to check whether the policy has run long enough to switch.

See [Writing a memory plugin](plugins/README.md) for state ownership and
[Changing plugins](../../../README.md#changing-plugins) for host selections.
