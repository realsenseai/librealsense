# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# A pose with no covariance (the layout of every pose before the D585) records and plays back unchanged

import time
import pytest
import pyrealsense2 as rs


def vec(x, y, z):
    v = rs.vector()
    v.x, v.y, v.z = x, y, z
    return v


def make_pose(i):
    p = rs.pose()
    p.translation = vec(0.5 + i, -0.25, 1e-3 * i)
    q = rs.quaternion()
    q.x, q.y, q.z, q.w = 0.0, 0.6, 0.0, 0.8
    p.rotation = q
    p.velocity = vec(0.1, 0.2, 0.3)
    p.tracker_confidence = 3
    return p


def values(p):
    v3 = lambda v: (v.x, v.y, v.z)
    return (v3(p.translation), (p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w), v3(p.velocity),
            p.tracker_confidence)


@pytest.mark.parametrize("ext", ["db3", "bag"])   # ROS2 and ROS1
def test_pose_without_covariance_plays_back(tmp_path, ext):
    path = str(tmp_path / f"pose.{ext}")
    sd = rs.software_device()
    sw_sensor = sd.add_sensor("Pose")
    stream = rs.pose_stream()
    stream.type, stream.index, stream.uid, stream.fps, stream.fmt = rs.stream.pose, 0, 0, 200, rs.format.six_dof
    profile = sw_sensor.add_pose_stream(stream)

    recorder = rs.recorder(path, sd)
    sensor = recorder.query_sensors()[0]
    sensor.open(profile)
    sensor.start(lambda f: None)
    for i in range(5):
        frame = rs.software_pose_frame()
        frame.data = make_pose(i)
        frame.timestamp = 1000 + 5 * i
        frame.domain = rs.timestamp_domain.hardware_clock
        frame.frame_number = i
        frame.profile = profile.as_pose_stream_profile()
        sw_sensor.on_pose_frame(frame)
    sensor.stop()
    sensor.close()
    del sensor, recorder

    player = rs.context().load_device(path)
    player.as_playback().set_real_time(False)
    sensor = player.query_sensors()[0]
    played = []
    sensor.open(sensor.get_stream_profiles()[0])
    sensor.start(lambda f: played.append((values(f.as_pose_frame().get_pose_data()),
                                          f.as_pose_frame().get_pose_covariance().valid)))
    deadline = time.monotonic() + 10
    while len(played) < 5 and time.monotonic() < deadline:
        time.sleep(0.05)
    sensor.stop()
    sensor.close()
    assert played == [(values(make_pose(i)), 0) for i in range(5)]
