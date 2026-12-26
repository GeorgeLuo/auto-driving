# Writing a plan plugin

Put the class in `<plugin_id>/plugin.py`. Register it with a
`module.path:Class` spec in the [plan catalog](../catalog.json). Give it a unique `plugin_id` within
plan and implement [`plan(context, candidates)`](../../../../autonomy/decision_cycle/plan/plugin.py).

## Returning a plan

Use `candidate.is_active(context.frame_id)` to find the commands eligible
for this cycle. Return one [`ActionPlan`](../../../../autonomy/decision_cycle/plan/values.py)
with the complete candidate list, `context.frame_id`, `context.timestamp_ms`
and the plugin's ID as `selector_id`.

| Status | Command, reason and confidence | Contributions |
|---|---|---|
| `idle` | No command, empty reason and no confidence | None |
| `selected` | Copy all three from the candidate named by `selected_proposal_id` | That candidate with weight `1.0` and role `selected` |
| `composed` | Supply the plan's own command and reason. Confidence may be `None`. | Name each contributing candidate once with a finite weight and a role |

See [`highest_confidence`](highest_confidence/plugin.py) for selection and
[`follow_policy`](../README.md#following-a-policy) for coordination with
proposal plugins.

## Missing proposals and errors

An absent proposal step gives the plugin an empty tuple. A failed proposal
step skips the plugin. The [runner](../../../../autonomy/decision_cycle/plan/runner.py)
checks the returned plan's frame, selector ID and candidate IDs. If the
plugin raises or that check fails, the runner returns no plan and action
holds. Explicit reset errors propagate.
