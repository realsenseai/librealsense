# License: Apache 2.0. See LICENSE file in root directory.

import threading

import pyrealsense2 as rs
import pytest


def record_stream(filename, stream_type):
    device = rs.software_device()
    sensor = device.add_sensor("Test")
    if stream_type == rs.stream.depth:
        stream = rs.video_stream()
        stream.type, stream.fmt, stream.fps = stream_type, rs.format.z16, 30
        stream.width, stream.height, stream.bpp = 16, 16, 2
        frame = rs.software_video_frame()
        frame.profile = sensor.add_video_stream(stream).as_video_stream_profile()
        frame.bpp = stream.bpp
        frame.stride = stream.width * stream.bpp
        publish = sensor.on_video_frame
    else:
        stream = rs.motion_stream()
        stream.type, stream.fmt, stream.fps = stream_type, rs.format.motion_xyz32f, 200
        frame = rs.software_motion_frame()
        frame.profile = sensor.add_motion_stream(stream).as_motion_stream_profile()
        frame.data = rs.vector()
        publish = sensor.on_motion_frame

    frame.domain = rs.timestamp_domain.hardware_clock
    recorder = rs.recorder(filename, device, False)
    sensor.open(frame.profile)
    sensor.start(rs.frame_queue(3))
    try:
        for i in range(1, 4):
            frame.frame_number = i
            frame.timestamp = i * 1000.0 / stream.fps
            if stream_type == rs.stream.depth:
                # the SDK takes ownership of the pixels after each publish
                frame.pixels = bytes(frame.stride * stream.height)
            publish(frame)
    finally:
        sensor.stop()
        sensor.close()
        del recorder


@pytest.mark.parametrize("stream_type", [rs.stream.depth, rs.stream.accel])
def test_non_realtime_pipeline_callback(tmp_path, stream_type):
    filename = str(tmp_path / "stream.db3")
    record_stream(filename, stream_type)
    pipe = rs.pipeline()
    config = rs.config()
    config.enable_device_from_file(filename, repeat_playback=False)
    config.enable_stream(stream_type)
    profile = config.resolve(rs.pipeline_wrapper(pipe))
    profile.get_device().as_playback().set_real_time(False)

    received = []
    done = threading.Event()

    def on_frame(frame):
        received.append(frame.get_frame_number())
        if len(received) == 3:
            done.set()

    pipe.start(config, on_frame)
    try:
        done.wait(5)
        assert received == [1, 2, 3]
    finally:
        pipe.stop()
