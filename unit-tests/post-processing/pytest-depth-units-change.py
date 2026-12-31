# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Depth units are per-frame data, and can change while streaming without a new stream profile. The processing blocks
# must use each frame's units: these tests send the same scene in different units and expect the same results.

import numpy as np
import pytest
import pyrealsense2 as rs

import sw_depth_color as sw

WIDTH, HEIGHT = 640, 480
# Powers of two, so that the same distance gives exactly the same meters in either unit
UNITS = (2.0 ** -10, 2.0 ** -11, 2.0 ** -10)
NEAR_M, FAR_M = 1024 * 2.0 ** -10, 1331 * 2.0 ** -10  # 1.0 m and 1.3 m


def scene(units):
    """Near in the top half, far in the bottom half: 0.3 m apart, below the vertical occlusion threshold (0.5 m) but
    above half of it, so that a threshold scaled with the wrong units finds an occlusion there"""
    depth = np.full((HEIGHT, WIDTH), round(NEAR_M / units), dtype=np.uint16)
    depth[HEIGHT // 2:] = round(FAR_M / units)
    return depth


@pytest.fixture
def send_frames():
    """Yields send(index, units) -> (depth frame, color frame) from a software stereo depth sensor whose color sensor
    is right above it, as the pointcloud's vertical occlusion scan expects"""
    d = sw.depth_and_color((WIDTH, HEIGHT), (WIDTH, HEIGHT), (0, 0.05, 0),
                           {rs.option.depth_units: 0.001,  # differs from every frame's units
                            rs.option.stereo_baseline: 50.0})
    depth_queue, color_queue = rs.frame_queue(10, True), rs.frame_queue(10, True)
    color = np.full((HEIGHT, WIDTH, 3), 128, dtype=np.uint8)

    def send(index, units):
        d.depth_sensor.on_video_frame(sw.make_frame(d.depth_profile, scene(units), 2, WIDTH, index, units))
        d.color_sensor.on_video_frame(sw.make_frame(d.color_profile, color, 3, WIDTH, index))
        return depth_queue.wait_for_frame(5000).as_depth_frame(), color_queue.wait_for_frame(5000)

    with sw.streaming(d, depth_queue, color_queue):
        yield send


def test_units_transform(send_frames):
    ut = rs.units_transform()
    for index, units in enumerate(UNITS, 1):
        depth, _ = send_frames(index, units)
        meters = np.asanyarray(ut.process(depth).get_data()).view(np.float32)
        assert np.array_equal(meters, scene(units) * np.float32(units)), f"frame {index} in units {units}"


def test_units_transform_passes_through_non_z16(send_frames):
    # DISTANCE is already in meters and disparity is not depth: neither may be read as Z16 and scaled again
    ut = rs.units_transform()
    depth, _ = send_frames(1, UNITS[0])
    meters = ut.process(depth)
    assert meters.get_profile().format() == rs.format.distance
    again = ut.process(meters)
    assert again.get_profile().format() == rs.format.distance
    assert np.array_equal(np.asanyarray(again.get_data()), np.asanyarray(meters.get_data()))

    disparity = rs.disparity_transform(True).process(depth)
    out = ut.process(disparity)
    assert out.get_profile().format() == rs.format.disparity32
    assert np.array_equal(np.asanyarray(out.get_data()), np.asanyarray(disparity.get_data()))


def test_disparity_transform(send_frames):
    to_disparity = rs.disparity_transform(True)
    to_depth = rs.disparity_transform(False)
    first = None
    for index, units in enumerate(UNITS, 1):
        depth, _ = send_frames(index, units)
        disparity = to_disparity.process(depth)
        values = np.asanyarray(disparity.get_data()).copy()
        if first is None:
            first = values
        assert np.array_equal(values, first), f"frame {index} in units {units}: the disparity changed with the units"
        back = to_depth.process(disparity)
        assert np.array_equal(np.asanyarray(back.get_data()), np.asanyarray(depth.get_data())), f"frame {index}"
        assert back.as_depth_frame().get_units() == units


def test_colorized_disparity(send_frames):
    to_disparity = rs.disparity_transform(True)
    colorizer = rs.colorizer()
    colorizer.set_option(rs.option.visual_preset, 2)  # Near: a fixed 0.3-1.5 m range, no histogram equalization
    first = None
    for index, units in enumerate(UNITS, 1):
        depth, _ = send_frames(index, units)
        colors = np.asanyarray(colorizer.process(to_disparity.process(depth)).get_data()).copy()
        if first is None:
            first = colors
            assert not np.array_equal(colors[0, 0], colors[-1, 0]), "near and far have the same color"
        assert np.array_equal(colors, first), f"frame {index} in units {units}: the colors changed with the units"


def test_pointcloud(send_frames):
    pc = rs.pointcloud()
    first = None
    for index, units in enumerate(UNITS, 1):
        depth, color = send_frames(index, units)
        pc.map_to(color)
        vertices = np.asanyarray(pc.calculate(depth).get_vertices()).view(np.float32).reshape(-1, 3).copy()
        # The step is below the occlusion threshold, so the occlusion filter must not remove any point
        assert vertices[:, 2].all(), f"frame {index} in units {units}: {np.sum(vertices[:, 2] == 0)} points removed"
        if first is None:
            first = vertices
        assert np.array_equal(vertices, first), f"frame {index} in units {units}"
