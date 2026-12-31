# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs


def make_sensor():
    dev = rs.software_device()
    return dev.add_sensor("SoftwareSensor")


def test_add_read_only_option_can_be_updated():
    sensor = make_sensor()
    sensor.add_read_only_option(rs.option.depth_units, 0.001)

    assert sensor.supports(rs.option.depth_units)
    assert sensor.is_option_read_only(rs.option.depth_units)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.001)
    r = sensor.get_option_range(rs.option.depth_units)
    assert r.min == pytest.approx(0.001)
    assert r.max == pytest.approx(0.001)
    assert r.step == 0
    assert r.default == pytest.approx(0.001)

    sensor.set_read_only_option(rs.option.depth_units, 0.002)

    assert sensor.is_option_read_only(rs.option.depth_units)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.002)
    r = sensor.get_option_range(rs.option.depth_units)
    assert r.min == pytest.approx(0.002)
    assert r.max == pytest.approx(0.002)
    assert r.step == 0
    assert r.default == pytest.approx(0.002)

    sensor.set_read_only_option(rs.option.depth_units, 0.005)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.005)

    with pytest.raises(RuntimeError, match="read-only"):
        sensor.set_option(rs.option.depth_units, 0.003)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.005)


def test_updated_read_only_option_affects_new_frames():
    dev = rs.software_device()
    sensor = dev.add_sensor("Stereo Module")
    sensor.add_read_only_option(rs.option.depth_units, 0.001)

    vs = rs.video_stream()
    vs.type, vs.index, vs.uid = rs.stream.depth, 0, 0
    vs.fmt, vs.bpp, vs.width, vs.height, vs.fps = rs.format.z16, 2, 4, 2, 30
    profile = sensor.add_video_stream(vs)
    sensor.open([profile])
    queue = rs.frame_queue(10)
    sensor.start(queue)
    try:
        def publish(raw_value, frame_number):
            frame = rs.software_video_frame()
            frame.profile = profile.as_video_stream_profile()
            frame.stride, frame.bpp = 8, 2
            frame.timestamp, frame.frame_number = float(frame_number), frame_number
            frame.pixels = np.full((2, 4), raw_value, dtype=np.uint16)
            sensor.on_video_frame(frame)
            return queue.wait_for_frame()

        depth = publish(1500, 1).as_depth_frame()
        assert depth.get_units() == pytest.approx(0.001)
        assert depth.get_distance(1, 1) == pytest.approx(1.5)

        sensor.set_read_only_option(rs.option.depth_units, 0.002)
        depth = publish(1500, 2).as_depth_frame()
        assert depth.get_units() == pytest.approx(0.002)
        assert depth.get_distance(1, 1) == pytest.approx(3.0)
    finally:
        sensor.stop()
        sensor.close()


def test_readonly_option_with_range_can_be_updated():
    sensor = make_sensor()
    sensor.add_option(rs.option.depth_units, rs.option_range(0, 1, 0.001, 0.001), False)

    sensor.set_read_only_option(rs.option.depth_units, 0.002)

    assert sensor.is_option_read_only(rs.option.depth_units)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.002)
    r = sensor.get_option_range(rs.option.depth_units)
    assert r.min == 0
    assert r.max == 1
    assert r.step == pytest.approx(0.001)
    assert r.default == pytest.approx(0.001)
    with pytest.raises(RuntimeError, match="read-only"):
        sensor.set_option(rs.option.depth_units, 0.003)


def test_writable_option_is_not_updated_through_read_only_api():
    sensor = make_sensor()
    sensor.add_option(rs.option.depth_units, rs.option_range(0, 1, 0.001, 0.001), True)

    with pytest.raises(RuntimeError, match="not read-only"):
        sensor.set_read_only_option(rs.option.depth_units, 0.002)
    assert sensor.get_option(rs.option.depth_units) == pytest.approx(0.001)
