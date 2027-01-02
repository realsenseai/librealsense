# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

from pathlib import Path

import numpy as np
import pyrealsense2 as rs
import pytest


@pytest.fixture
def dimensioner(monkeypatch):
    examples = Path(__file__).resolve().parents[2] / "wrappers" / "python" / "examples"
    monkeypatch.syspath_prepend(str(examples / "box_dimensioner_multicam"))
    from calibration_kabsch import Transformation
    from measurement_task import calculate_boundingbox_points

    intrinsics = rs.intrinsics()
    intrinsics.width, intrinsics.height = 640, 480
    intrinsics.fx = intrinsics.fy = 400
    intrinsics.ppx, intrinsics.ppy = 320, 240
    intrinsics.model = rs.distortion.none
    extrinsics = rs.extrinsics()
    extrinsics.rotation = np.eye(3).flatten().tolist()
    extrinsics.translation = [0., 0., 0.]
    devices = {}
    for name, distance in [("near", 1.), ("far", 1.5)]:
        pose = Transformation(np.eye(3), np.array([0., 0., -distance]))
        devices[name] = [pose, {rs.stream.color: intrinsics}, extrinsics]
    return calculate_boundingbox_points, devices


@pytest.mark.parametrize("side_height", [None, 0.08])
def test_height_uses_calibration_plane_when_bottom_is_occluded(dimensioner, side_height):
    measure, devices = dimensioner
    # A 30 x 20 cm lid is 20 cm above the chessboard. Neither view sees the base.
    x, y = np.meshgrid(np.linspace(-0.15, 0.15, 31), np.linspace(-0.10, 0.10, 21))
    cloud = np.vstack((x.ravel(), y.ravel(), np.full(x.size, -0.20)))
    if side_height is not None:
        cloud = np.column_stack((cloud, [0.15, 0., -side_height]))

    corners, length, width, height = measure(cloud, devices)
    assert height == pytest.approx(0.20)
    assert sorted([length, width]) == pytest.approx([0.20, 0.30])
    for name, distance in [("near", 1.), ("far", 1.5)]:
        top, base = np.split(corners[name], 2)
        expected = np.array([0.30, 0.20]) * 400
        np.testing.assert_allclose(np.ptp(top, axis=0), expected / (distance - 0.20), atol=1e-4)
        np.testing.assert_allclose(np.ptp(base, axis=0), expected / distance, atol=1e-4)


def test_threshold_rejects_plane_noise_before_measuring(dimensioner):
    measure, devices = dimensioner
    x, y = np.meshgrid(np.linspace(-0.15, 0.15, 31), np.linspace(-0.10, 0.10, 21))
    lid = np.vstack((x.ravel(), y.ravel(), np.full(x.size, -0.20)))
    cloud = np.column_stack((lid, [0.60, 0., -0.02]))
    _, length, width, height = measure(cloud, devices, depth_threshold=0.03)
    assert sorted([length, width]) == pytest.approx([0.20, 0.30])
    assert height == pytest.approx(0.20)
    assert measure(cloud, devices, depth_threshold=0.25) == ({}, 0, 0, 0)
