# Plan

One plan plugin turns the [proposal candidates](../proposal/README.md)
into a command for action or an idle plan. Arming a different plan plugin
replaces the current one.

The default `most_confident` preset runs
[`highest_confidence`](plugins/highest_confidence/plugin.py). It selects
the active candidate with the highest confidence. A missing confidence
ranks below every number, and the lower plugin ID wins ties. With no
active candidates the plan is idle.

## Following a policy

Use [`follow_policy`](plugins/follow_policy/plugin.py) with a collection
that supplies a policy cycler and executor proposals. Configure policies on
the [cycler](../shared/policy.py). The plan reads `proposal.policy` and
selects the first active executor with the matching policy tag, in policy
order. It stays idle on an exit, without a policy or without an eligible
executor.

After arming the collection, add [applied control history](../memory/README.md#applied-controls)
for the cycler and select the plan preset. Replace `chase` with your host name.

```sh
./cli/automa plugins arm --host-name chase --name memory/control_runs
./cli/automa plugins arm --host-name chase --preset plan/follow_policy
```

See the [catalog](catalog.json) for both presets,
[Writing a plan plugin](plugins/README.md) for plan validation and
[Changing plugins](../../../README.md#changing-plugins) for host selections.
