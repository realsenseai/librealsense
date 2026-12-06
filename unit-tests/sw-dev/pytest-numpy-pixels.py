# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pyrealsense2 as rs


def test_non_contiguous_pixels_preserve_values():
    width = height = 64
    dev = rs.software_device()
    sensor = dev.add_sensor("S")

    stream = rs.video_stream()
    stream.type = rs.stream.depth
    stream.index = 0
    stream.uid = 0
    stream.width = width
    stream.height = height
    stream.bpp = 2
    stream.fmt = rs.format.z16
    stream.fps = 30
    profile = sensor.add_video_stream(stream).as_video_stream_profile()

    queue = rs.frame_queue(10)
    sensor.open([profile])
    sensor.start(queue)
    try:
        pixels = np.arange(width * height, dtype=np.uint16).reshape(height, width)
        view = pixels.T  # non-contiguous view

        frame = rs.software_video_frame()
        frame.pixels = view
        frame.stride = width * 2
        frame.bpp = 2
        frame.frame_number = 1
        frame.profile = profile
        sensor.on_video_frame(frame)

        got = np.frombuffer(bytes(queue.poll_for_frame().as_video_frame().get_data()),
                            dtype=np.uint16).reshape(height, width)
        expected = np.ascontiguousarray(view)
        assert np.array_equal(got, expected), "non-contiguous pixels changed values"
    finally:
        sensor.stop()
        sensor.close()
