# Memory shared library

[`ledger.py`](evidence_ledger/ledger.py) defines the bounded evidence ledger.
[`reduction.py`](evidence_ledger/reduction.py) applies one observation and
the retention limits. [`bounded_evidence`](../plugins/bounded_evidence/plugin.py)
owns the ledger in shared memory and publishes the retained records.

Keep reusable memory code in `shared/<topic>/<module>.py`. The framework
loads plugins from the [catalog](../catalog.json). Plugins can import these
helpers directly without importing another plugin.
