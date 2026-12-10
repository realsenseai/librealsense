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


def make_running_motion_sensor():
    dev = rs.software_device()
    sensor = dev.add_sensor("SoftwareSensor")
    motion_stream = rs.motion_stream()
    motion_stream.type = rs.stream.accel
    motion_stream.fmt = rs.format.motion_xyz32f
    motion_stream.fps = 250
    profile = sensor.add_motion_stream(motion_stream).as_motion_stream_profile()
    sensor.open([profile])
    queue = rs.frame_queue(10)
    sensor.start(queue)
    return sensor, queue, profile


def make_running_pose_sensor():
    dev = rs.software_device()
    sensor = dev.add_sensor("SoftwareSensor")
    pose_stream = rs.pose_stream()
    pose_stream.type = rs.stream.pose
    pose_stream.fmt = rs.format.six_dof
    pose_stream.fps = 30
    profile = sensor.add_pose_stream(pose_stream).as_pose_stream_profile()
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


def test_software_motion_frame_can_be_reused():
    sensor, queue, profile = make_running_motion_sensor()
    try:
        frame = rs.software_motion_frame()
        frame.profile = profile
        frame.timestamp = 1.0

        first = rs.vector()
        first.x, first.y, first.z = 0.0, 1.0, 2.0
        frame.data = first
        frame.frame_number = 1
        sensor.on_motion_frame(frame)

        # The SDK gets a copy; the Python frame keeps its payload for readback.
        assert (frame.data.x, frame.data.y, frame.data.z) == (0.0, 1.0, 2.0)

        second = rs.vector()
        second.x, second.y, second.z = 3.0, 4.0, 5.0
        frame.data = second
        frame.frame_number = 2
        sensor.on_motion_frame(frame)

        got_first = rs.motion_frame(queue.wait_for_frame()).get_motion_data()
        got_second = rs.motion_frame(queue.wait_for_frame()).get_motion_data()
        assert (got_first.x, got_first.y, got_first.z) == (0.0, 1.0, 2.0)
        assert (got_second.x, got_second.y, got_second.z) == (3.0, 4.0, 5.0)
    finally:
        sensor.stop()
        sensor.close()


def test_software_pose_frame_can_be_reused():
    sensor, queue, profile = make_running_pose_sensor()
    try:
        frame = rs.software_pose_frame()
        frame.profile = profile
        frame.timestamp = 1.0

        first = rs.pose()
        first.translation.x = 1.0
        frame.data = first
        frame.frame_number = 1
        sensor.on_pose_frame(frame)

        # The SDK gets a copy; the Python frame keeps its payload for readback.
        assert frame.data.translation.x == 1.0

        second = rs.pose()
        second.translation.x = 2.0
        frame.data = second
        frame.frame_number = 2
        sensor.on_pose_frame(frame)

        got_first = rs.pose_frame(queue.wait_for_frame()).get_pose_data()
        got_second = rs.pose_frame(queue.wait_for_frame()).get_pose_data()
        assert got_first.translation.x == 1.0
        assert got_second.translation.x == 2.0
    finally:
        sensor.stop()
        sensor.close()


def _sanitizer_allocated_bytes():
    # Live allocated bytes under ASan/LSan, or None in a plain build.
    try:
        import ctypes
        fn = getattr(ctypes.CDLL(None), "__sanitizer_get_current_allocated_bytes", None)
        if fn is None:
            return None
        fn.restype = ctypes.c_size_t
        return fn()
    except Exception:
        return None


def _run_one_per_sample(kind, count):
    if kind == "motion":
        sensor, queue, profile = make_running_motion_sensor()
    elif kind == "pose":
        sensor, queue, profile = make_running_pose_sensor()
    else:
        sensor, queue, profile = make_running_sensor()
    try:
        for i in range(count):
            if kind == "motion":
                frame = rs.software_motion_frame()
                frame.profile = profile
                value = rs.vector()
                value.x, value.y, value.z = 0.0, 1.0, 2.0
                frame.data = value
                frame.frame_number = i
                sensor.on_motion_frame(frame)
            elif kind == "pose":
                frame = rs.software_pose_frame()
                frame.profile = profile
                value = rs.pose()
                value.translation.x = 1.0
                frame.data = value
                frame.frame_number = i
                sensor.on_pose_frame(frame)
            else:
                frame = make_frame(profile)
                frame.pixels = np.full((HEIGHT, WIDTH), i % 7, dtype=np.uint16)
                frame.frame_number = i
                sensor.on_video_frame(frame)
            queue.wait_for_frame()
            del frame
    finally:
        sensor.stop()
        sensor.close()


def test_software_frames_one_per_sample_do_not_leak():
    import gc
    count = 2000
    for kind in ("motion", "pose", "video"):
        _run_one_per_sample(kind, 50)
        gc.collect()
        before = _sanitizer_allocated_bytes()
        _run_one_per_sample(kind, count)
        gc.collect()
        after = _sanitizer_allocated_bytes()
        if before is not None and after is not None:
            # Each frame is freed on destruction; slack stays far below one payload per frame.
            assert after - before < 8192, (kind, before, after)


def test_pixels_view_keeps_the_frame_alive():
    import gc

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

    frame = make_frame(profile)
    payload = np.arange(WIDTH * HEIGHT, dtype=np.uint16).reshape(HEIGHT, WIDTH)
    frame.pixels = payload
    view = np.asarray(frame.pixels)
    del frame
    gc.collect()

    # The view must keep the frame, and its buffer, alive (checked under ASan).
    assert np.array_equal(view, payload)
