"""Compare the two floor-support rules at the same native V1 decision boundary."""

from collections import Counter
from dataclasses import replace
import json
from pathlib import Path
from statistics import NormalDist
import tempfile
import unittest
from unittest.mock import patch

import numpy as np

from autonomy.decision_cycle.cycle import DecisionCycle
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import VIEW_RANGE, KeyframeTopometricSlam, envelope
from implementations.decision_cycle.proposal.plugins.mission_fsm.phases import MissionConfig
from scripts.spatial_benchmark import run
from scripts.spatial_benchmark.simulator import launch, resolve_sim_binary
from scripts.spatial_benchmark.streaks import _convention_a_overshoots, swept_wall_ranges

HANDOFF = 13
WINDOW = 100
EXPLORE_Z = NormalDist().inv_cdf(1 - MissionConfig().eps_explore)


class _Handoff:
    """Update both estimators on the approach. Give Strategy the keyframe seam at the fork."""

    def __init__(self, oracle, trajectory):
        self.trajectory = trajectory
        self.oracle = oracle
        self.keyframe = KeyframeTopometricSlam(
            footprint_radius=trajectory.scene.action_seconds(trajectory.scene.radius), frame_end_delivery=True,
        )
        self.gates = Counter()
        self.forward = None
        self.handoff_state = None

    def update(self, state, inputs, **upstream):
        oracle_state, keyframe_state = state or (None, None)
        keyframe_state, estimate = self.keyframe.update(keyframe_state, inputs, **upstream)
        if inputs.frame_index < HANDOFF:
            oracle_state, estimate = self.oracle.update(oracle_state, inputs, **upstream)
        else:
            clearance = estimate.envelope
            counts, _ = _convention_a_overshoots(clearance, self.trajectory)
            self.gates.update(counts)
            if inputs.frame_index == HANDOFF:
                self.handoff_state = keyframe_state
                i = int(np.argmin(np.abs(clearance.bearings)))
                self.forward = {
                    "pose": self.trajectory.latest.pose,
                    "source": clearance.provenance[i],
                    "unverified_path": clearance.zero_parallax[i],
                    "lower": clearance.tau[i] - EXPLORE_Z * clearance.sigma[i],
                    "true_wall": swept_wall_ranges(self.trajectory, np.array([0.0]))[0],
                }
        return (oracle_state, keyframe_state), estimate


class NativeFloorEvidenceTests(unittest.TestCase):
    def setUp(self):
        try:
            self.binary = resolve_sim_binary()
        except FileNotFoundError as exc:
            self.skipTest(str(exc))
        self.trial = next(t for t in run.load_suite("eval_suite_v1") if t.trial_id == "V1")
        self.out = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def _simulate(self, trial, out, **options):
        with launch(run.MAPS_DIR / f"{trial.map_name}.json", sim_bin=self.binary) as simulator:
            return run.run_trial(trial, simulator, out, strict_only=True, **options)

    def _approach(self):
        # Retain full-precision actions so the obstacle arm starts at the same physical pose.
        actions = []
        original = DecisionCycle.run

        def record(cycle, context):
            result = original(cycle, context)
            actions.append(result.action)
            return result

        with patch.object(DecisionCycle, "run", record):
            self._simulate(replace(self.trial, budget=HANDOFF - 1), self.out / "approach")
        return actions

    def _arm(self, actions, *, obstacle, require_parallax):
        document, layout = run._load_trial(self.trial)
        if obstacle:
            document["map"]["obstacles"].append({
                "id": "low-block", "x": -0.71, "z": 1.675, "width": 0.12, "depth": 0.34,
                "height": 0.03, "rotationRadians": 0.0, "boundary": False,
            })
        original_cycle = DecisionCycle.run
        original_floor = envelope._floor_mask
        fork = None

        def apply_approach(cycle, context):
            result = original_cycle(cycle, context)
            if context.frame_index >= HANDOFF:
                return result
            action = actions[context.frame_index - 1]
            return replace(result, action=action, control=action.control)

        def floor_support(*args, **kwargs):
            verified, imaged = original_floor(*args, **kwargs)
            return verified, verified if require_parallax else imaged

        def instrument(oracle, trajectory, _layout):
            nonlocal fork
            fork = _Handoff(oracle, trajectory)
            return fork

        out = self.out / f"obstacle-{obstacle}-parallax-{require_parallax}"
        with (
            patch.object(run, "_load_trial", return_value=(document, layout)),
            patch.object(DecisionCycle, "run", apply_approach),
            patch.object(envelope, "_floor_mask", floor_support),
        ):
            summary = self._simulate(replace(self.trial, budget=WINDOW), out, instrument_slam=instrument)
        trace = [json.loads(line) for line in (out / "trace.jsonl").read_text().splitlines()]
        self.assertEqual(len(trace), WINDOW)
        self.assertEqual(summary["spec"]["contacts"], 0)
        return fork, trace

    def _check_floor_history(self, fork):
        state = fork.handoff_state
        # The legacy window dropped the 0.05 ring sample at +45 degrees. Its inward
        # half-ring offset made it the first barrier intersecting the forward swept disk.
        point = state.pose.points(0.05 * np.array([[2 ** -0.5, 2 ** -0.5]]))
        radius = fork.keyframe.radius
        scans = [(envelope._world_pose(place.pose, scan), scan) for place in state.places for scan in place.scans]
        scans.sort(key=lambda item: item[1].tick, reverse=True)
        retained, _, footprint = envelope._scan_window(state.pose, state.places, VIEW_RANGE, radius)

        def support(items):
            # Only the views decide here: nothing is remembered from the map.
            views = envelope._views(items, state.height, state.optics, VIEW_RANGE, state.prior_scale)
            forgotten = (np.zeros(len(point), bool), np.zeros(len(point), bool))
            verified, imaged = envelope._floor_mask(point, footprint, views, views, radius, remembered=forgotten)
            return verified.item(), imaged.item()

        self.assertEqual(support(retained), (False, True))
        self.assertEqual(support(scans), (False, True))

    def test_same_approach_with_and_without_a_low_obstacle(self):
        actions = self._approach()
        handoff_pose = None
        for obstacle in (False, True):
            for require_parallax in (True, False):
                with self.subTest(obstacle=obstacle, require_parallax=require_parallax):
                    fork, trace = self._arm(actions, obstacle=obstacle, require_parallax=require_parallax)
                    forward = fork.forward
                    if handoff_pose is None:
                        handoff_pose = forward["pose"]
                    self.assertEqual(forward["pose"], handoff_pose)
                    self.assertEqual(fork.gates["polar_abstain_contact_overshoots"], 0)
                    self.assertEqual(fork.gates["polar_monocular_lower_overshoots"], 0)
                    self.assertLessEqual(forward["lower"], forward["true_wall"])
                    after = trace[HANDOFF - 1:]
                    sweeps = sum(row["sweep_bearing"] is not None and row["throttle"] != 0 for row in after)
                    ordinary = sum(row["sweep_bearing"] is None and row["throttle"] != 0 for row in after)
                    print(f"V1 obstacle={obstacle} require_parallax={require_parallax} "
                          f"lower={forward['lower']:.4f} true_wall={forward['true_wall']:.4f} "
                          f"source={forward['source']} sweeps={sweeps} ordinary={ordinary}")
                    if require_parallax:
                        self.assertEqual(forward["source"], "abstain")
                        self.assertGreater(sweeps, 0)
                    else:
                        self.assertTrue(forward["unverified_path"])
                        self.assertGreater(ordinary, 0)
                        if obstacle:
                            self.assertLess(forward["true_wall"], 0.25)
                            self.assertGreater(forward["lower"], 0)
                        else:
                            self.assertGreater(forward["lower"], 0.50)
                            self._check_floor_history(fork)
