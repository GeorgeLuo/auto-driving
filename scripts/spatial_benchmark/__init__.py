"""Closed-loop benchmark for the spatial contract, with truth-backed understanding providers.

The runner steps the native simulator in lockstep with the decision cycle. In
oracle mode every understanding provider reads the simulator instead of the
camera: it knows exactly what the camera has seen and nothing more. Strategy
plugins are the production ones and read only the spatial contract, so a trial
that fails here fails on strategy, not perception. Truth stays in this package;
nothing under ``implementations/`` imports it.
"""
