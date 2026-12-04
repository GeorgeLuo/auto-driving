"""Memoize immutable prefixes of #607's raster projection during each trial.

The estimator inputs, projection order and float32 fusion operations stay
identical. Compare the projected rasters against #607's uncached implementation
periodically before accepting the grade. This file lives on the experiment branch.
"""
import os
import sys
from dataclasses import fields
from functools import lru_cache

import numpy as np

sys.path.insert(0, os.getcwd())
from implementations.decision_cycle.memory.plugins.topometric_slam import keyframe
from implementations.decision_cycle.memory.plugins.topometric_slam.keyframe import raster
from scripts.spatial_benchmark.__main__ import main

original_project = raster.project
raster.floor_contributions = lru_cache(maxsize=512)(raster.floor_contributions)
raster.endpoints = lru_cache(maxsize=512)(raster.endpoints)


def copy_fusion(fusion):
    return raster.Fusion(*(getattr(fusion, item.name).copy() for item in fields(raster.Fusion)))


def add_scan(fusion, grid, pose, scan, *, height, optics, far, radius, scale):
    if height is not None and optics is not None:
        raster._project_scan(grid, scan, pose, height=height, optics=optics, far=far, scale=scale, fusion=fusion)
    local = np.frombuffer(scan.footprint, dtype="<i2").reshape(-1, 2) / raster.SCALE
    if len(local):
        positions = pose.points(local)
        raster._certify(grid, positions, radius, fusion.traversed)
        i, j, inside = grid.cells(*positions.T)
        fusion.centres[i[inside], j[inside]] = True
    contact = np.frombuffer(scan.contacts, dtype="<i2").reshape(-1, 2) / raster.SCALE
    if len(contact):
        xy = pose.points(raster._polar(contact[:, 0], np.full(len(contact), radius)))
        i, j, inside = grid.cells(*xy.T)
        np.maximum.at(fusion.contact, (i[inside], j[inside]), contact[inside, 1])


def memoize_projection():
    configuration = None
    history = ()
    prefixes = {}
    calls = 0

    def project(grid, places, *, height, optics, far, radius, scale=1.0):
        nonlocal configuration, history, prefixes, calls
        settings = grid, height, optics, far, radius, scale
        scans = tuple((place.pose.compose(scan.pose), scan) for place in places for scan in place.scans)
        shared = 0
        if settings == configuration:
            for before, after in zip(history, scans):
                if before != after:
                    break
                shared += 1
        else:
            prefixes = {}
        offset = max((size for size in prefixes if size <= shared), default=0)
        prefixes = {size: saved for size, saved in prefixes.items() if size <= offset and size % 8 == 0}
        fusion = copy_fusion(previous) if (previous := project.last if offset == len(history) and offset else prefixes.get(offset)) is not None else raster.Fusion.empty(grid.shape)
        for index in range(offset, len(scans)):
            pose, scan = scans[index]
            add_scan(fusion, grid, pose, scan, height=height, optics=optics, far=far, radius=radius, scale=scale)
            if (index + 1) % 8 == 0:
                prefixes[index + 1] = copy_fusion(fusion)
        configuration, history = settings, scans
        project.last = copy_fusion(fusion)
        if len(scans) not in prefixes:
            prefixes[len(scans)] = project.last
        observations = fusion.observations()
        calls += 1
        if calls <= 5 or calls % 64 == 0:
            reference = original_project(grid, places, height=height, optics=optics, far=far, radius=radius, scale=scale)
            for item in fields(raster.Observations):
                np.testing.assert_array_equal(getattr(observations, item.name), getattr(reference, item.name),
                                              err_msg=f"Projection changed at decision {calls}: {item.name}")
        return observations

    return project


keyframe.project = memoize_projection()
main()
