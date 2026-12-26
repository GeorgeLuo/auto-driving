# Writing a memory plugin

Put the class in `<plugin_id>/plugin.py`. Register it with a
`module.path:Class` spec in the [memory catalog](../catalog.json). Give it a unique `plugin_id` within
memory and a [`MemoryPluginContract`](../../../../autonomy/decision_cycle/memory/plugin.py)
named `contract`. Describe its assumptions, limitations and published
`belief_ids`. Use `belief_ids=()` for a plugin that publishes no beliefs.

## Updating memory

Implement `update(context)`. Read the current observation with
[`read_observation(context.shared_memory)`](../../../../autonomy/decision_cycle/observation/publication.py).
The runner calls each plugin in order with `sensor_frame=None`, even when
the observation is missing. An update failure stops the cycle.

Keep history under `memory.<plugin_id>.<name>` in `context.shared_memory`.
For data that other steps use, follow the
[publication contract](../../../../autonomy/decision_cycle/memory/publication.py).
The last write to each key wins.

- For retained evidence, publish a new tuple of records at `EVIDENCE_KEY`.
  The runner identifies `evidence_publisher` by object identity. Mutating a
  value in place or reassigning the same object leaves attribution unchanged.
- For a learned value and its checks, store a [`Belief`](../../../../autonomy/decision_cycle/memory/beliefs.py)
  at `belief_key(belief_id)`. Read it back there on the next update.
  Use JSON data for the learned value. Confidence is `None` until the first check.

## Reset and diagnostics

On explicit reset the [runner](../../../../autonomy/decision_cycle/memory/runner.py)
clears declared beliefs before calling the optional `reset(shared_memory)`.
Fresh state written during reset survives. The runner records reset errors.
[Disarming](../../../../autonomy/decision_cycle/restage.py) filters out the
removed plugin's state without calling its reset hook.

An optional `status(shared_memory)` returns a JSON summary. The report lists
plugins in selection order with each plugin's ID and state. Invalid summaries
produce `status_error`. A ledger can use the
[`LEDGER_SUMMARY_KEYS`](../../../../autonomy/decision_cycle/memory/interface.py)
that the CLI and viewers display.
