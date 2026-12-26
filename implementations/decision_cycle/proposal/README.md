# Proposal

Each selected plugin reads the cycle context and returns one candidate for
the [plan step](../plan/README.md). A candidate can explain why the plugin
has no command to offer.

The default `obstruction_avoidance` preset runs
[`avoid_recent_obstruction`](plugins/avoid_recent_obstruction/plugin.py).
It steers away from a recent obstruction with a usable left or right
location. By default it reads `memory.evidence` from
[`bounded_evidence`](../memory/README.md#retained-evidence). Any producer
can supply compatible records, and `evidence_key` selects a different key.

The [catalog](catalog.json) sets the accepted evidence kinds, maximum age,
steering magnitude and throttle. A record can still be in memory after
it becomes too old for this plugin to use.

See [Writing a proposal plugin](plugins/README.md) for candidate validation
and [Changing plugins](../../../README.md#changing-plugins) for host selections.
