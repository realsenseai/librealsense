# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pyrealsense2 as rs

WIDTH, HEIGHT = 64, 4


class DepthSource:
    def __init__(self):
        intrinsics = rs.intrinsics()
        intrinsics.width = WIDTH
        intrinsics.height = HEIGHT
        intrinsics.ppx = WIDTH / 2
        intrinsics.ppy = HEIGHT / 2
        intrinsics.fx = 60.0
        intrinsics.fy = 60.0
        intrinsics.model = rs.distortion.none
        intrinsics.coeffs = [0, 0, 0, 0, 0]

        self.device = rs.software_device()
        self.sensor = self.device.add_sensor("Depth")
        self.sensor.add_read_only_option(rs.option.depth_units, 0.001)
        vs = rs.video_stream()
        vs.type, vs.index, vs.uid = rs.stream.depth, 0, 0
        vs.width, vs.height, vs.fps = WIDTH, HEIGHT, 60
        vs.bpp, vs.fmt, vs.intrinsics = 2, rs.format.z16, intrinsics
        self.profile = self.sensor.add_video_stream(vs).as_video_stream_profile()
        self.queue = rs.frame_queue(8)
        self.sensor.open(self.profile)
        self.sensor.start(self.queue)
        self.frame_number = 0

    def close(self):
        self.sensor.stop()
        self.sensor.close()

    def depth_frame(self, pixels):
        pixels = np.asarray(pixels, dtype=np.uint16)
        self.frame_number += 1
        frame = rs.software_video_frame()
        frame.pixels = pixels.flatten()
        frame.bpp = 2
        frame.stride = 2 * WIDTH
        frame.timestamp = 100.0 * self.frame_number
        frame.domain = rs.timestamp_domain.hardware_clock
        frame.frame_number = self.frame_number
        frame.profile = self.profile
        self.sensor.on_video_frame(frame)
        return self.queue.wait_for_frame(5000).as_depth_frame()


def process(filter_block, frame):
    out = filter_block.process(frame)
    return np.asarray(out.get_data(), dtype=np.uint16).reshape(HEIGHT, WIDTH).copy()


def make_filter(delta=None):
    f = rs.spatial_filter()
    f.set_option(rs.option.filter_magnitude, 1)
    if delta is not None:
        f.set_option(rs.option.filter_smooth_delta, delta)
    return f


def step_frame(step):
    row = np.full(WIDTH, 1000, dtype=np.uint16)
    row[WIDTH // 2:] += step
    return np.tile(row, (HEIGHT, 1))


def assert_same_frame(actual, expected, message):
    if not np.array_equal(actual, expected):
        first = tuple(int(v) for v in np.argwhere(actual != expected)[0])
        raise AssertionError(
            f"{message}: first={list(first)} actual={actual[first].tolist()} expected={expected[first].tolist()}"
        )


def test_spatial_filter_smooth_delta_applies_after_first_frame():
    source = DepthSource()
    try:
        flat = np.full((HEIGHT, WIDTH), 1000, dtype=np.uint16)

        default_out = process(make_filter(), source.depth_frame(step_frame(10)))
        assert not np.array_equal(default_out, step_frame(10))

        streaming = make_filter()
        process(streaming, source.depth_frame(flat))
        streaming.set_option(rs.option.filter_smooth_delta, 5)
        assert streaming.get_option(rs.option.filter_smooth_delta) == 5.0
        got_lower = process(streaming, source.depth_frame(step_frame(10)))
        expected_lower = process(make_filter(5), source.depth_frame(step_frame(10)))
        assert np.array_equal(expected_lower, step_frame(10))
        assert_same_frame(got_lower, expected_lower, "runtime smooth delta 5")

        streaming.set_option(rs.option.filter_smooth_delta, 50)
        assert streaming.get_option(rs.option.filter_smooth_delta) == 50.0
        got_higher = process(streaming, source.depth_frame(step_frame(30)))
        expected_higher = process(make_filter(50), source.depth_frame(step_frame(30)))
        assert not np.array_equal(expected_higher, step_frame(30))
        assert_same_frame(got_higher, expected_higher, "runtime smooth delta 50")
    finally:
        source.close()
