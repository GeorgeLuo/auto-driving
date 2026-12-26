# Writing a proposal plugin

Put the class in `<plugin_id>/plugin.py`. Register it with a
`module.path:Class` spec in the [proposal catalog](../catalog.json). Give it a unique `plugin_id`
within proposal and implement [`propose(context)`](../../../../autonomy/decision_cycle/proposal/plugin.py).

## Returning a candidate

Plugins run in selection order and share `context.shared_memory`. The map
can be `None` offline. Use [`read_observation`](../../../../autonomy/decision_cycle/observation/publication.py)
for the current observation or read published history as
[`avoid_recent_obstruction`](avoid_recent_obstruction/plugin.py) does.

Return one [`ActionProposal`](../../../../autonomy/decision_cycle/proposal/values.py)
with the plugin's ID and `context.frame_id`. The constructor derives
`proposal_id`. Give every candidate a reason.

- For an active candidate, use `fresh` or `retained` for both `lifecycle`
  and `freshness`, set `available=True` and supply a command and at least one
  source reference.
- To abstain, use `lifecycle="inactive"`, `freshness="none"`,
  `available=False` and `command=None`.

## Errors and reset

The [runner](../../../../autonomy/decision_cycle/proposal/runner.py) replaces
an exception, wrong return type or incorrect identity with an error
candidate. Other plugins can still propose. A returned candidate that fails
lifecycle or size validation fails the entire step with
`action_proposal_matrix_violated`. The plan step skips that cycle.

Check `plugin_report()` for individual errors and timings. The runner's
`failure_count` counts failures of the whole step.

An explicit reset calls the optional `reset()` or `reset(shared_memory)`.
Reset errors propagate. [Disarming](../../../../autonomy/decision_cycle/restage.py)
removes the plugin's state without calling its reset hook. Keep history
under `proposal.<plugin_id>.<name>` in the shared map.
