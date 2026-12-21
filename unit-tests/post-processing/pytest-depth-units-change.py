# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Depth units are per-frame data, and can change while streaming without a new stream profile. The processing blocks
# must use each frame's units: these tests send the same scene in different units and expect the same results.

from contextlib import ExitStack

import numpy as np
import pytest
import pyrealsense2 as rs

WIDTH, HEIGHT = 640, 480
# Powers of two, so that the same distance gives exactly the same meters in either unit
UNITS = (2.0 ** -10, 2.0 ** -11, 2.0 ** -10)
NEAR_M, FAR_M = 1024 * 2.0 ** -10, 1331 * 2.0 ** -10  # 1.0 m and 1.3 m


def make_intrinsics():
    i = rs.intrinsics()
    i.width, i.height = WIDTH, HEIGHT
    i.ppx, i.ppy = WIDTH / 2.0, HEIGHT / 2.0
    i.fx = i.fy = float(WIDTH)
    i.model = rs.distortion.brown_conrady
    i.coeffs = [0, 0, 0, 0, 0]
    return i


def add_stream(sensor, stream_type, uid, fmt, bpp):
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid, vs.fmt, vs.bpp = stream_type, 0, uid, fmt, bpp
    vs.width, vs.height, vs.fps = WIDTH, HEIGHT, 30
    vs.intrinsics = make_intrinsics()
    return sensor.add_video_stream(vs)


def make_frame(profile, pixels, bpp, index, depth_units=0.0):
    f = rs.software_video_frame()
    f.pixels = pixels.tobytes()
    f.bpp, f.stride = bpp, WIDTH * bpp
    f.timestamp, f.frame_number = index * 33, index
    f.domain = rs.timestamp_domain.system_time
    f.profile = profile.as_video_stream_profile()
    f.depth_units = depth_units
    return f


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
    sw_dev = rs.software_device()
    depth_sensor = sw_dev.add_sensor("Depth")
    depth_sensor.add_read_only_option(rs.option.depth_units, 0.001)  # differs from every frame's units
    depth_sensor.add_read_only_option(rs.option.stereo_baseline, 50.0)
    color_sensor = sw_dev.add_sensor("Color")
    depth_profile = add_stream(depth_sensor, rs.stream.depth, 0, rs.format.z16, 2)
    color_profile = add_stream(color_sensor, rs.stream.color, 1, rs.format.rgb8, 3)
    extrinsics = rs.extrinsics()
    extrinsics.rotation = [1, 0, 0, 0, 1, 0, 0, 0, 1]
    extrinsics.translation = [0, 0.05, 0]
    depth_profile.register_extrinsics_to(color_profile, extrinsics)
    queues = {depth_sensor: rs.frame_queue(10, True), color_sensor: rs.frame_queue(10, True)}
    color = np.full((HEIGHT, WIDTH, 3), 128, dtype=np.uint8)

    def send(index, units):
        depth_sensor.on_video_frame(make_frame(depth_profile, scene(units), 2, index, units))
        color_sensor.on_video_frame(make_frame(color_profile, color, 3, index))
        return queues[depth_sensor].wait_for_frame(5000).as_depth_frame(), queues[color_sensor].wait_for_frame(5000)

    with ExitStack() as cleanup:
        for sensor, profile in ((depth_sensor, depth_profile), (color_sensor, color_profile)):
            sensor.open(profile)
            cleanup.callback(sensor.close)
            sensor.start(queues[sensor])
            cleanup.callback(sensor.stop)
        yield send


def test_units_transform(send_frames):
    to_meters = rs.units_transform()
    for index, units in enumerate(UNITS, 1):
        depth, _ = send_frames(index, units)
        meters = np.asanyarray(to_meters.process(depth).get_data()).view(np.float32)
        expected = np.asanyarray(depth.get_data()) * np.float32(units)
        assert np.array_equal(meters, expected), f"frame {index} in units {units}"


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
