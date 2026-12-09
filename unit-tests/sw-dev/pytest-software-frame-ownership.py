# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pyrealsense2 as rs

WIDTH, HEIGHT, BPP = 4, 2, 2


def make_running_sensor():
    dev = rs.software_device()
    sensor = dev.add_sensor("SoftwareSensor")
    video_stream = rs.video_stream()
    video_stream.type = rs.stream.depth
    video_stream.fmt = rs.format.z16
    video_stream.width = WIDTH
    video_stream.height = HEIGHT
    video_stream.bpp = BPP
    video_stream.fps = 30
    profile = rs.video_stream_profile(sensor.add_video_stream(video_stream))
    sensor.open([profile])
    queue = rs.frame_queue(10)
    sensor.start(queue)
    return sensor, queue, profile


def make_frame(profile):
    frame = rs.software_video_frame()
    frame.profile = profile
    frame.stride = WIDTH * BPP
    frame.bpp = BPP
    frame.timestamp = 1.0
    return frame


def test_software_video_frame_can_be_reused():
    sensor, queue, profile = make_running_sensor()
    try:
        frame = make_frame(profile)
        first = np.arange(WIDTH * HEIGHT, dtype=np.uint16).reshape(HEIGHT, WIDTH)
        second = np.full((HEIGHT, WIDTH), 7, dtype=np.uint16)

        frame.pixels = first
        frame.frame_number = 1
        sensor.on_video_frame(frame)

        # The SDK owns the buffer after on_video_frame(); the frame must not keep a
        # second owner that would free it again on the next assignment.
        assert np.asarray(frame.pixels).size == 0

        frame.pixels = second
        frame.frame_number = 2
        sensor.on_video_frame(frame)

        assert np.array_equal(np.array(queue.wait_for_frame().get_data()), first)
        assert np.array_equal(np.array(queue.wait_for_frame().get_data()), second)
    finally:
        sensor.stop()
        sensor.close()
