"""Run one policy as a separate process that gets camera images and simulated time only.

`policy_host.py FILE` loads a Python file that defines `policy` and answers each
observation on standard input with one action on standard output. compare.py
starts a new host for every drive. See docs/compare.md for the format.
"""

from __future__ import annotations

import importlib.util
import json
import os
import sys
from numbers import Real
from pathlib import Path
from typing import BinaryIO

from lockstep import Action, Observation, Policy


def load_policy(path: Path) -> Policy:
    """Import a policy file together with any modules beside it."""
    sys.path.insert(0, str(path.parent))
    spec = importlib.util.spec_from_file_location("policy", path)
    if spec is None or spec.loader is None:
        raise ImportError(f"{path.name} is not a Python file")
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    # A same-size edit within one second can otherwise reuse stale bytecode.
    exec(compile(path.read_bytes(), str(path), "exec"), vars(module))
    policy = getattr(module, "policy", None)
    if not callable(policy):
        raise TypeError(f"{path.name} must define policy, which takes an Observation and returns an Action")
    return policy


def serve(policy: Policy, observations: BinaryIO, actions: BinaryIO) -> None:
    """Answer one observation at a time until they end."""
    while line := observations.readline():
        header = json.loads(line)
        view = Observation(header["frameIndex"], header["simulationTimeSeconds"], header["simulationTimeMs"],
                           header["width"], header["height"], observations.read(header["bytes"]))
        action = policy(view)
        if not isinstance(action, Action):
            raise TypeError(f"policy must return an Action, not {type(action).__name__}")
        for value in (action.steering, action.throttle):
            if isinstance(value, bool) or not isinstance(value, Real):
                raise TypeError("Steering and throttle must be numbers")
        reply = {"motion": action.motion, "steering": float(action.steering), "throttle": float(action.throttle)}
        actions.write(json.dumps(reply).encode() + b"\n")
        actions.flush()


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: policy_host.py FILE", file=sys.stderr)
        return 2
    # Keep both pipes for the protocol. Whatever the policy prints joins the
    # diagnostics, and it cannot read the next image by accident.
    observations, actions = os.fdopen(os.dup(0), "rb"), os.fdopen(os.dup(1), "wb")
    os.dup2(2, 1)
    with open(os.devnull, "rb") as nothing:
        os.dup2(nothing.fileno(), 0)
    serve(load_policy(Path(sys.argv[1]).resolve()), observations, actions)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
