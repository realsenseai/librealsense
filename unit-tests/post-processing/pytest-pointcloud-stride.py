# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs

import sw_depth_color as sw

WIDTH, HEIGHT = 64, 48
PACKED_STRIDE = WIDTH * 2
PADDED_STRIDES = (PACKED_STRIDE + 1, PACKED_STRIDE + 16)
PIXELS = (1000 + np.arange(HEIGHT)[:, None] * 100 + np.arange(WIDTH)[None, :]).astype(np.uint16)


def padded_bytes(pixels, stride):
    buffer = bytearray(stride * HEIGHT)
    for y in range(HEIGHT):
        row = bytearray(stride)
        row[:WIDTH * 2] = pixels[y].astype("<u2").tobytes()
        if stride > WIDTH * 2:
            row[WIDTH * 2:] = b"\xAA" * (stride - WIDTH * 2)
        buffer[y * stride:(y + 1) * stride] = row
    return bytes(buffer)


def depth_frame(profile, pixels, stride, index):
    frame = rs.software_video_frame()
    frame.pixels = pixels if isinstance(pixels, (bytes, bytearray)) else pixels.tobytes()
    frame.bpp = 2
    frame.stride = stride
    frame.timestamp = index * 33.0
    frame.frame_number = index
    frame.domain = rs.timestamp_domain.system_time
    frame.profile = profile.as_video_stream_profile()
    frame.depth_units = 0.001
    return frame


def vertices(pointcloud, depth):
    points = pointcloud.calculate(depth)
    return np.asanyarray(points.get_vertices()).view(np.float32).reshape(HEIGHT, WIDTH, 3).copy()


@pytest.fixture
def publish_depth():
    device = rs.software_device()
    sensor = device.add_sensor("Stereo Module")
    sensor.add_read_only_option(rs.option.depth_units, 0.001)
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid = rs.stream.depth, 0, 0
    vs.width, vs.height, vs.fps = WIDTH, HEIGHT, 30
    vs.bpp, vs.fmt, vs.intrinsics = 2, rs.format.z16, sw.make_intrinsics(WIDTH, HEIGHT)
    sensor.add_video_stream(vs)
    profile = sensor.get_stream_profiles()[0].as_video_stream_profile()
    queue = rs.frame_queue(10, True)
    sensor.open(profile)
    sensor.start(queue)

    def publish(pixels, stride, index):
        sensor.on_video_frame(depth_frame(profile, pixels, stride, index))
        return queue.wait_for_frame(5000).as_depth_frame()

    try:
        yield publish
    finally:
        sensor.stop()
        sensor.close()


def test_pointcloud_uses_padded_depth_rows(publish_depth):
    pointcloud = rs.pointcloud()
    expected = vertices(pointcloud, publish_depth(PIXELS.tobytes(), PACKED_STRIDE, 1))

    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(padded_bytes(PIXELS, stride), stride, index)
        assert depth.get_stride_in_bytes() == stride
        assert depth.get_distance(1, 1) == pytest.approx(float(PIXELS[1, 1]) * 0.001, rel=1e-6)
        got = vertices(pointcloud, depth)
        assert np.array_equal(got, expected), f"stride {stride}: {np.argwhere(got != expected)[0].tolist()}"


@pytest.fixture
def send_frames():
    device = sw.depth_and_color((WIDTH, HEIGHT), (WIDTH, HEIGHT), (0, 0.05, 0),
                               {rs.option.depth_units: 0.001,
                                rs.option.stereo_baseline: 50.0})
    depth_queue, color_queue = rs.frame_queue(10, True), rs.frame_queue(10, True)
    color = np.full((HEIGHT, WIDTH, 3), 128, dtype=np.uint8)

    def send(pixels, stride, index):
        device.depth_sensor.on_video_frame(
            depth_frame(device.depth_profile, pixels, stride, index))
        device.color_sensor.on_video_frame(sw.make_frame(device.color_profile, color, 3, WIDTH, index))
        return depth_queue.wait_for_frame(5000).as_depth_frame(), color_queue.wait_for_frame(5000)

    with sw.streaming(device, depth_queue, color_queue):
        yield send


def test_pointcloud_with_mapped_color_uses_padded_depth(send_frames):
    def calculate(pixels, stride, index):
        depth, color = send_frames(pixels, stride, index)
        pointcloud = rs.pointcloud()
        pointcloud.map_to(color)
        points = pointcloud.calculate(depth)
        got_vertices = np.asanyarray(points.get_vertices()).view(np.float32).reshape(HEIGHT, WIDTH, 3).copy()
        got_uv = np.asanyarray(points.get_texture_coordinates()).view(np.float32).reshape(HEIGHT, WIDTH, 2).copy()
        return got_vertices, got_uv

    expected_vertices, expected_uv = calculate(PIXELS.tobytes(), PACKED_STRIDE, 1)
    for index, stride in enumerate(PADDED_STRIDES, 2):
        got_vertices, got_uv = calculate(padded_bytes(PIXELS, stride), stride, index)
        assert np.array_equal(got_vertices, expected_vertices), f"stride {stride} vertices"
        assert np.array_equal(got_uv, expected_uv), f"stride {stride} texture coordinates"
