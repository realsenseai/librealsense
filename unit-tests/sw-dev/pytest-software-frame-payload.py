# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs

WIDTH, HEIGHT, BPP = 4, 2, 2


def make_video_sensor():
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
    sensor.start(rs.frame_queue(10))
    return sensor, profile


def make_motion_sensor():
    dev = rs.software_device()
    sensor = dev.add_sensor("SoftwareSensor")
    motion_stream = rs.motion_stream()
    motion_stream.type = rs.stream.accel
    motion_stream.fmt = rs.format.motion_xyz32f
    motion_stream.fps = 250
    profile = sensor.add_motion_stream(motion_stream).as_motion_stream_profile()
    sensor.open([profile])
    sensor.start(rs.frame_queue(10))
    return sensor, profile


def make_pose_sensor():
    dev = rs.software_device()
    sensor = dev.add_sensor("SoftwareSensor")
    pose_stream = rs.pose_stream()
    pose_stream.type = rs.stream.pose
    pose_stream.fmt = rs.format.six_dof
    pose_stream.fps = 30
    profile = sensor.add_pose_stream(pose_stream).as_pose_stream_profile()
    sensor.open([profile])
    sensor.start(rs.frame_queue(10))
    return sensor, profile


def test_video_frame_without_pixels_is_rejected():
    sensor, profile = make_video_sensor()
    try:
        frame = rs.software_video_frame()
        frame.profile = profile
        frame.stride = WIDTH * BPP
        frame.bpp = BPP
        frame.timestamp = 1.0
        frame.frame_number = 1

        # Without pixels there is no payload; the frame must be refused instead of delivered.
        with pytest.raises(RuntimeError, match="null pointer passed"):
            sensor.on_video_frame(frame)
    finally:
        sensor.stop()
        sensor.close()


def test_motion_frame_without_data_is_rejected():
    sensor, profile = make_motion_sensor()
    try:
        frame = rs.software_motion_frame()
        frame.profile = profile
        frame.timestamp = 1.0
        frame.frame_number = 1

        with pytest.raises(RuntimeError, match="null pointer passed"):
            sensor.on_motion_frame(frame)
    finally:
        sensor.stop()
        sensor.close()


def test_pose_frame_without_data_is_rejected():
    sensor, profile = make_pose_sensor()
    try:
        frame = rs.software_pose_frame()
        frame.profile = profile
        frame.timestamp = 1.0
        frame.frame_number = 1

        with pytest.raises(RuntimeError, match="null pointer passed"):
            sensor.on_pose_frame(frame)
    finally:
        sensor.stop()
        sensor.close()
