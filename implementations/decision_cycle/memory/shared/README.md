# Memory shared library

Plain code: functions, plus the working types they return. Code belongs here
when more than one memory plugin imports it.

## Topics

| Topic | Holds |
|---|---|
| `evidence_ledger/` | The bounded evidence ledger value (`ledger.py`) and the reduction of an observation into it (`reduction.py`). Each memory plugin keeps a ledger at its own key and publishes its records. |
| `spatial_contract/` | The spatial contract (`values.py`): the camera-free world state the last memory plugin publishes at `memory.seam` (`publication.py`). Proposal and plan plugins import this topic and nothing else from memory. |
| `spatial_understanding/` | The estimators behind the contract, as providers memory plugins host (`providers.py`): the values they publish (`values.py`, `publication.py`), what each reads on a tick (`inputs.py`), and how the last memory plugin composes the contract from them (`seam.py`). |
| `spatial_understanding/hosting.py` | Hosts the provider update, carries its state and gathers the applied controls since the last update. |

## Rules

- Organize by topic: `shared/<topic>/<module>.py`. Add a new topic folder
  rather than nesting deeper.
- Code here is never a plugin and is never resolved by the framework.
- Add code here when a second plugin imports it, not before.
