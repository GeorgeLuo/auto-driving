"""Hold one command and ignore the camera. A baseline for policies that look."""

from lockstep import Action, Observation


def policy(_view: Observation) -> Action:
    return Action("forward", 0.0, 0.6)
