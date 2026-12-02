# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Pose of the D585 on-device tracker over USB, a stream of the Perception sensor: start/stop, rate, decoding, adding and
# closing it with the other Perception streams, and the stream rules of tracker mode.
# Keep the camera still: the tracker reaches RUNNING only after its initialization.

import math
import time
import pytest
import pyrealsense2 as rs
from pytest_check import check
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.device_type_exclude("GMSL"),   # no pose transport over GMSL yet
    pytest.mark.device_type_exclude("DDS"),
]

POSE_FPS = 200


def sensor_named(dev, name):
    for s in dev.query_sensors():
        if s.get_info(rs.camera_info.name) == name:
            return s
    return None


@pytest.fixture
def pose_sensor(test_device):
    dev, ctx = test_device
    s = sensor_named(dev, "Perception")
    if not s or not any(p.stream_type() == rs.stream.pose for p in s.get_stream_profiles()):
        pytest.skip("No pose stream: the device FW has no tracker")
    return s


def pose_profile(sensor):
    return next(p for p in sensor.get_stream_profiles() if p.stream_type() == rs.stream.pose)


def streams(sensor):
    return sorted(int(p.stream_type()) for p in sensor.get_active_streams())


def video_profile(sensor, stream, w, h, fps, fmt=None):
    for p in sensor.get_stream_profiles():
        v = p.as_video_stream_profile()
        if p.stream_type() == stream and v.width() == w and v.height() == h and p.fps() == fps \
                and (fmt is None or p.format() == fmt):
            return p
    pytest.fail(f"no {stream} {w}x{h}@{fps} profile")


def collect_poses(sensor, seconds):
    frames = []
    sensor.open(pose_profile(sensor))
    sensor.start(lambda f: frames.append((f.get_frame_number(), f.get_timestamp(),
                                          f.get_frame_metadata(rs.frame_metadata_value.tracker_state),
                                          f.as_pose_frame().get_pose_data())))
    try:
        time.sleep(seconds)
    finally:
        sensor.stop()
        sensor.close()
    return frames


def test_pose_rate_and_decode(pose_sensor):
    frames = collect_poses(pose_sensor, 5)
    rate = len(frames) / 5
    log.info(f"{len(frames)} poses, {rate:.1f}/s; states {sorted(set(f[2] for f in frames))}")
    check.between(rate, POSE_FPS * 0.9, POSE_FPS * 1.05)
    numbers = [f[0] for f in frames]
    check.equal(numbers, sorted(numbers), "frame numbers (FW sequence) increase")
    dropped = numbers[-1] - numbers[0] + 1 - len(numbers)
    check.less_equal(dropped, len(numbers) * 0.01, "sequence gaps")
    stamps = [f[1] for f in frames]
    check.is_true(all(b > a for a, b in zip(stamps, stamps[1:])), "timestamps increase")
    for _, _, state, p in frames:
        check.is_true(0 <= state <= int(rs.tracker_state.inertial_only), f"state {state}")
        q = p.rotation
        check.almost_equal(math.sqrt(q.x ** 2 + q.y ** 2 + q.z ** 2 + q.w ** 2), 1.0, abs=1e-3)


def test_pose_reaches_running(pose_sensor):
    frames = collect_poses(pose_sensor, 20)
    running = [f for f in frames if f[2] == int(rs.tracker_state.running)]
    assert running, f"tracker never reached RUNNING; states {sorted(set(f[2] for f in frames))}"
    # Still camera: the pose stays near the origin
    t = running[-1][3].translation
    check.less(math.sqrt(t.x ** 2 + t.y ** 2 + t.z ** 2), 0.1)
    # State-only frames before RUNNING carry the identity pose and confidence 0
    for _, _, state, p in frames:
        if state != int(rs.tracker_state.running):
            check.equal(p.tracker_confidence, 0)


def test_restart_starts_a_new_session(pose_sensor):
    collect_poses(pose_sensor, 1)
    frames = collect_poses(pose_sensor, 1)
    assert frames
    # The FW restarts the sequence at 0 per session; the first ~100 ms may arrive before start()
    check.less(frames[0][0], 100)


def test_pose_added_and_closed_live(pose_sensor):
    occupancy = next((p for p in pose_sensor.get_stream_profiles() if p.stream_type() == rs.stream.occupancy), None)
    if not occupancy:
        pytest.skip("No Occupancy stream to join the pose")
    poses, grids = [], []
    pose = pose_profile(pose_sensor)
    pose_sensor.open(pose)
    pose_sensor.start(lambda f: (poses if f.is_pose_frame() else grids).append(f.get_frame_number()))
    try:
        time.sleep(1)
        pose_sensor.open(occupancy)
        time.sleep(2)
        check.equal(streams(pose_sensor), sorted([int(rs.stream.pose), int(rs.stream.occupancy)]))
        check.greater(len(grids), 0, "Occupancy frames while the pose runs")
        pose_sensor.close([occupancy])
        check.equal(streams(pose_sensor), [int(rs.stream.pose)])
        before = len(poses)
        time.sleep(1)
        check.greater(len(poses) - before, POSE_FPS * 0.9, "the pose keeps streaming after Occupancy closes")
        pose_sensor.close([pose])
        check.equal(streams(pose_sensor), [])
    finally:
        if pose_sensor.get_active_streams():
            pose_sensor.stop()
            pose_sensor.close()


def test_pose_and_imu_exclusive(test_device, pose_sensor):
    dev, ctx = test_device
    motion = sensor_named(dev, "Motion Module")
    assert motion
    gyro = next(p for p in motion.get_stream_profiles() if p.stream_type() == rs.stream.gyro)

    pose_sensor.open(pose_profile(pose_sensor))
    try:
        with pytest.raises(RuntimeError, match="IMU"):
            motion.open(gyro)
    finally:
        pose_sensor.close()

    motion.open(gyro)
    try:
        with pytest.raises(RuntimeError, match="IMU"):
            pose_sensor.open(pose_profile(pose_sensor))
    finally:
        motion.close()


def count_frames(counts, seconds):
    before = dict(counts)
    time.sleep(seconds)
    return {k: counts[k] - before.get(k, 0) for k in counts}


def test_pose_added_to_running_color_and_depth(test_device, pose_sensor):
    # Tracker mode starts only with no other stream: the SDK restarts color and depth around it, both ways
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    color = sensor_named(dev, "RGB Camera")
    counts = {"depth": 0, "color": 0, "pose": 0}

    def counter(name):
        def cb(f):
            counts[name] += 1
        return cb

    depth.open(video_profile(depth, rs.stream.depth, 848, 480, 30, rs.format.z16))
    depth.start(counter("depth"))
    color.open(video_profile(color, rs.stream.color, 848, 480, 30))
    color.start(counter("color"))
    try:
        log.info(f"before the pose: {count_frames(counts, 2)}")
        pose_sensor.open(pose_profile(pose_sensor))
        pose_sensor.start(counter("pose"))
        try:
            n = count_frames(counts, 3)
            log.info(f"with the pose: {n}")
            check.greater(n["pose"], 2 * POSE_FPS)
            check.greater(n["depth"], 30)
            check.greater(n["color"], 30)
        finally:
            pose_sensor.stop()
            pose_sensor.close()
        n = count_frames(counts, 3)
        log.info(f"after the pose: {n}")
        check.greater(n["depth"], 30)
        check.greater(n["color"], 30)
    finally:
        for s in (color, depth):
            s.stop()
            s.close()


def test_pose_refused_with_other_profiles(test_device, pose_sensor):
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    depth.open(video_profile(depth, rs.stream.depth, 1280, 720, 30, rs.format.z16))
    try:
        with pytest.raises(RuntimeError, match="848x480@30"):
            pose_sensor.open(pose_profile(pose_sensor))
        check.is_true(depth.get_active_streams())   # left open
    finally:
        depth.close()


def test_profiles_while_pose_on(test_device, pose_sensor):
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    pose_sensor.open(pose_profile(pose_sensor))
    try:
        with pytest.raises(RuntimeError, match="848x480@30"):
            depth.open(video_profile(depth, rs.stream.depth, 1280, 720, 30, rs.format.z16))
        depth_frames = []
        depth.open(video_profile(depth, rs.stream.depth, 848, 480, 30, rs.format.z16))
        depth.start(lambda f: depth_frames.append(f.get_frame_number()))
        time.sleep(3)
        depth.stop()
        depth.close()
        log.info(f"{len(depth_frames)} depth frames in tracker mode")
        check.greater(len(depth_frames), 30)
    finally:
        pose_sensor.close()


def test_pipeline_pose_only(test_device, pose_sensor):
    dev, ctx = test_device
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.pose, rs.format.six_dof, POSE_FPS)
    pipe = rs.pipeline(ctx)
    pipe.start(cfg)
    try:
        for _ in range(50):
            pf = pipe.wait_for_frames().get_pose_frame()
            assert pf
            cov = pf.get_pose_covariance()
            if cov.valid:
                # Diagonal of the 6x6 upper triangle: variances are not negative
                for k in (0, 6, 11, 15, 18, 20):
                    check.greater_equal(cov.pose[k], 0)
    finally:
        pipe.stop()
