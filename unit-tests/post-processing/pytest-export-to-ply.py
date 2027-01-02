# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs

import sw_depth_color as sw

SIZE = 8
Y, X = np.mgrid[0:SIZE, 0:SIZE]
DEPTH = (1000 + Y * SIZE + X).astype(np.uint16)
COLOR = np.stack([X * 30, Y * 30, 255 - (Y * SIZE + X)], axis=-1).astype(np.uint8)    # no two pixels alike


@pytest.fixture
def frames():
    """A depth + color frameset of the same camera: each depth pixel sees the same pixel of the color image"""
    d = sw.depth_and_color((SIZE, SIZE), (SIZE, SIZE), (0, 0, 0))
    sync = rs.syncer()
    with sw.streaming(d, sync, sync):
        for index in range(1, 11):
            d.depth_sensor.on_video_frame(sw.make_frame(d.depth_profile, DEPTH, 2, SIZE, index))
            d.color_sensor.on_video_frame(sw.make_frame(d.color_profile, COLOR, 3, SIZE, index))
            fs = sync.wait_for_frames()
            if fs.size() == 2:
                break
        assert fs.size() == 2, "syncer never produced a depth + color frameset"
        yield fs


def map_points(frames):
    pointcloud = rs.pointcloud()
    pointcloud.map_to(frames.get_color_frame())
    return pointcloud.calculate(frames.get_depth_frame())


def save_to_ply(frames, path):
    exporter = rs.save_to_ply(path)
    exporter.set_option(rs.save_to_ply.option_ply_mesh, 0)
    exporter.process(frames)


def export_to_ply(frames, path):
    map_points(frames).export_to_ply(path, frames.get_color_frame())


def test_texture_coordinates_are_pixel_over_size(frames):
    uv = np.asanyarray(map_points(frames).get_texture_coordinates()).view(np.float32).reshape(SIZE, SIZE, 2)
    np.testing.assert_allclose(uv, np.stack([X, Y], axis=-1) / SIZE, atol=1e-5)


@pytest.mark.parametrize("export", [save_to_ply, export_to_ply])
def test_each_point_has_the_color_of_its_pixel(frames, export, tmp_path):
    path = tmp_path / "cloud.ply"
    export(frames, str(path))
    header, _, body = path.read_bytes().partition(b"end_header")
    assert f"element vertex {SIZE * SIZE}".encode() in header
    vertices = np.frombuffer(body[body.index(b"\n") + 1:], [("xyz", "<f4", 3), ("rgb", "u1", 3)], SIZE * SIZE)
    np.testing.assert_allclose(-vertices["xyz"][:, 2], DEPTH.ravel() * 0.001, atol=1e-5)
    np.testing.assert_array_equal(vertices["rgb"], COLOR.reshape(-1, 3))
