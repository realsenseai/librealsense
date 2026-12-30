# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

from pathlib import Path

import numpy as np
import pytest


@pytest.fixture
def draw(monkeypatch):
    examples = Path(__file__).resolve().parents[2] / "wrappers" / "python" / "examples"
    monkeypatch.syspath_prepend(str(examples))
    from pointcloud_rasterizer import draw_points
    return draw_points


@pytest.mark.parametrize("order", [[0, 1, 2], [2, 1, 0], [1, 0, 2]])
def test_nearest_point_supplies_the_texture(draw, order):
    image = np.zeros((2, 3, 3), np.uint8)
    texture = np.array([[[10, 0, 0], [0, 20, 0], [0, 0, 30]]], np.uint8)
    xy = np.array([[1.1, 0.2], [1.8, 0.1], [1.0, 0.8]])
    z = np.array([3., 1., 2.], np.float32)
    uv = np.array([[0., 0.], [1. / 3, 0.], [2. / 3, 0.]])

    draw(image, xy[order], z[order], uv[order], texture)
    np.testing.assert_array_equal(image[0, 1], texture[0, 1])
    assert np.count_nonzero(image) == 1


@pytest.mark.parametrize("painter", [True, False])
def test_clipped_points_leave_the_background_intact(draw, painter):
    image = np.full((2, 3, 3), 17, np.uint8)
    xy = np.array([[np.nan, np.nan], [-0.1, 0.], [3., 0.], [1., 2.], [np.inf, 1.]])
    with np.errstate(invalid="raise"):
        draw(image, xy, np.ones(len(xy)), np.zeros_like(xy), np.zeros_like(image), painter)
    assert (image == 17).all()


def test_equal_nearest_depth_prefers_the_last_input_point(draw):
    image = np.zeros((1, 1, 3), np.uint8)
    texture = np.arange(9, dtype=np.uint8).reshape(1, 3, 3)
    xy = np.zeros((3, 2))
    uv = np.array([[0., 0.], [1. / 3, 0.], [2. / 3, 0.]])
    draw(image, xy, np.array([1., 1., 2.]), uv, texture)
    np.testing.assert_array_equal(image[0, 0], texture[0, 1])


def test_unsorted_mode_and_texture_edges(draw):
    image = np.zeros((2, 3, 3), np.uint8)
    texture = np.arange(12, dtype=np.uint8).reshape(2, 2, 3)
    xy = np.array([[2., 1.], [2., 1.], [0., 0.]])
    z = np.array([1., 2., 3.])
    uv = np.array([[0., 0.], [1., 1.], [0., 1.]])
    draw(image, xy, z, uv, texture, painter=False)
    np.testing.assert_array_equal(image[1, 2], texture[1, 1])
    np.testing.assert_array_equal(image[0, 0], texture[1, 0])
