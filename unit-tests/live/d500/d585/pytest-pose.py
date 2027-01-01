# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Pose of the D585 on-device tracker over USB and GMSL, a stream of the Perception sensor: start/stop, rate, decoding,
# adding and closing it with the other Perception streams, the pipeline open order, and the IMU and depth around tracker mode.
# Keep the camera still: the tracker reaches RUNNING only after its initialization.

import bisect
import math
import threading
import time
import pytest
import pyrealsense2 as rs
import pyrsutils as rsutils
from pytest_check import check
from rspy.pytest.device_helpers import require_min_fw_version
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.device_exclude("Dual RGB"),   # the tracker sends no pose in dual RGB
    pytest.mark.device_type_exclude("DDS"),
    pytest.mark.requires(fw="7.62.8662.19384"),   # the pose at report ID 8
]

POSE_FPS = 200
RUNNING_TIMEOUT = 30   # seconds for a still camera's tracker to reach RUNNING


def sensor_named(dev, name):
    return next((s for s in dev.query_sensors() if s.get_info(rs.camera_info.name) == name), None)


# The D5x5 with a dedicated color sensor (3C), the devices with tracker mode: ds::is_tracker_pid() in librealsense
TRACKER_PIDS = {"0C02", "0C03", "0C05", "0C06", "0C08"}


@pytest.fixture(scope="module")
def pose_sensor(test_device):
    dev, ctx = test_device
    s = sensor_named(dev, "Perception")
    if not s or not any(p.stream_type() == rs.stream.pose for p in s.get_stream_profiles()):
        pytest.skip("no pose stream: the FW has no tracker")
    pid = dev.get_info(rs.camera_info.product_id).upper()
    if pid not in TRACKER_PIDS:
        pytest.skip(f"PID {pid} is not a D5x5 3C: no tracker mode")
    # Linux powers the IMU for a few seconds after the camera enumerates, and the FW refuses tracker mode meanwhile
    deadline = time.monotonic() + 10
    while True:
        try:
            s.open(pose_profile(s))
            s.close()
            return s
        except RuntimeError:
            if time.monotonic() > deadline:
                raise
            time.sleep(0.5)


def is_gmsl(dev):
    return dev.get_info(rs.camera_info.connection_type) == "GMSL"


def occupancy_profile(dev, sensor):
    """An Occupancy profile that can run with the pose, or None."""
    if is_gmsl(dev):
        return None   # the FW refuses it with the pose over GMSL
    return next((p for p in sensor.get_stream_profiles() if p.stream_type() == rs.stream.occupancy), None)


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
    sensor.start(lambda f: frames.append((f.get_frame_number(), f.get_frame_metadata(rs.frame_metadata_value.frame_timestamp),
                                          f.get_frame_metadata(rs.frame_metadata_value.tracker_state),
                                          f.as_pose_frame().get_pose_data(), f.get_frame_timestamp_domain())))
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
    check.is_true(all(b > a for a, b in zip(stamps, stamps[1:])), "device timestamps increase")
    # Global time is the default, and needs a few clock samples: judge the last second
    check.equal({f[4] for f in frames[-POSE_FPS:]}, {rs.timestamp_domain.global_time}, "the pose alone gets global time")
    for _, _, state, p, _ in frames:
        check.is_true(0 <= state <= int(rs.tracker_state.inertial_only), f"state {state}")
        q = p.rotation
        check.almost_equal(math.sqrt(q.x ** 2 + q.y ** 2 + q.z ** 2 + q.w ** 2), 1.0, abs=1e-3)


def pose_values(f):
    """Everything a pose frame carries, as plain numbers."""
    p, cov = f.as_pose_frame().get_pose_data(), f.as_pose_frame().get_pose_covariance()
    v3 = lambda v: (v.x, v.y, v.z)
    return (f.get_frame_number(), v3(p.translation), (p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w), v3(p.velocity),
            v3(p.acceleration), v3(p.angular_velocity), v3(p.angular_acceleration), p.tracker_confidence, p.mapper_confidence,
            cov.valid, tuple(cov.pose))


def record_poses(dev, path, seconds):
    """Poses seen live while `dev` records them into `path`, with Occupancy started in the same start() when there is
    one; also returns the Occupancy frame count. The file is closed on return."""
    recorder = rs.recorder(path, dev)
    poses, grids = [], []
    sensor = sensor_named(recorder, "Perception")
    occupancy = occupancy_profile(dev, sensor)
    sensor.open([pose_profile(sensor)] + ([occupancy] if occupancy else []))
    sensor.start(lambda f: poses.append(pose_values(f)) if f.is_pose_frame() else grids.append(f.get_frame_number()))
    try:
        time.sleep(seconds)
    finally:
        sensor.stop()
        sensor.close()
    return poses, len(grids)


def test_pose_record_playback(test_device, pose_sensor, tmp_path):
    """A recorded pose plays back unchanged, as a pose frame of a pose stream, next to a Perception stream started with it."""
    dev, ctx = test_device
    path = str(tmp_path / "pose.db3")
    recorded, grids = record_poses(dev, path, 3)
    assert recorded, "no pose reached the recorder"

    player = rs.context().load_device(path)
    player.as_playback().set_real_time(False)
    sensor = sensor_named(player, "Perception")
    profiles = sensor.get_stream_profiles()
    check.equal(sorted(int(p.stream_type()) for p in profiles),
                sorted([int(rs.stream.pose)] + ([int(rs.stream.occupancy)] if grids else [])))
    played, played_grids = [], []
    sensor.open(profiles)
    sensor.start(lambda f: played.append(pose_values(f)) if f.is_pose_frame() else played_grids.append(f.get_frame_number()))
    deadline = time.monotonic() + 30
    while len(played) < len(recorded) and time.monotonic() < deadline:
        time.sleep(0.1)
    sensor.stop()
    sensor.close()
    log.info(f"{len(recorded)} poses and {grids} grids recorded, {len(played)} and {len(played_grids)} played back")
    assert played == recorded
    if grids:
        check.greater(len(played_grids), 0, "Occupancy started with the pose is recorded too")


def test_pose_reaches_running(pose_sensor):
    frames = collect_poses(pose_sensor, 20)
    running = [f for f in frames if f[2] == int(rs.tracker_state.running)]
    assert running, f"tracker never reached RUNNING; states {sorted(set(f[2] for f in frames))}"
    # Still camera: the pose stays near the origin
    t = running[-1][3].translation
    check.less(math.sqrt(t.x ** 2 + t.y ** 2 + t.z ** 2), 0.1)
    # State-only frames before RUNNING carry the identity pose and confidence 0
    for _, _, state, p, _ in frames:
        if state != int(rs.tracker_state.running):
            check.equal(p.tracker_confidence, 0)


def test_restart_starts_a_new_session(pose_sensor):
    collect_poses(pose_sensor, 1)
    frames = collect_poses(pose_sensor, 1)
    assert frames
    # The FW restarts the sequence at 0 per session; the first ~100 ms may arrive before start()
    check.less(frames[0][0], 100)


@pytest.mark.device_type_exclude("GMSL")   # the FW refuses Occupancy with the pose
def test_pose_added_and_closed_live(test_device, pose_sensor):
    dev, ctx = test_device
    occupancy = occupancy_profile(dev, pose_sensor)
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


def test_depth_while_pose_on(test_device, pose_sensor):
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    pose_sensor.open(pose_profile(pose_sensor))
    try:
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


@pytest.mark.parametrize("global_time", [True, False], ids=["global", "hardware"])
def test_pose_timestamps_match_depth(test_device, pose_sensor, global_time):
    """Pose and depth timestamps share one domain and clock, so each depth frame has a pose close to it."""
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    option = rs.option.global_time_enabled
    saved_pose, saved_depth = pose_sensor.get_option(option), depth.get_option(option)
    poses, depths = [], []
    pose_sensor.open(pose_profile(pose_sensor))
    pose_sensor.set_option(option, global_time)
    pose_sensor.start(lambda f: poses.append((f.get_timestamp(), f.get_frame_timestamp_domain())))
    try:
        depth.open(video_profile(depth, rs.stream.depth, 848, 480, 30, rs.format.z16))
        depth.set_option(option, global_time)
        depth.start(lambda f: depths.append((f.get_timestamp(), f.get_frame_timestamp_domain())))
        try:
            time.sleep(4)
        finally:
            depth.stop()
            poses_at_depth_stop = len(poses)
            depth.set_option(option, saved_depth)
            depth.close()
    finally:
        pose_sensor.stop()
        pose_sensor.set_option(option, saved_pose)
        pose_sensor.close()

    # Global time is ready only after a few clock samples: judge the last second
    expected = rs.timestamp_domain.global_time if global_time else rs.timestamp_domain.hardware_clock
    # The pose keeps streaming while depth stops: take 2 s of poses, to cover the last second of depth
    poses, depths = poses[:poses_at_depth_stop][-2 * POSE_FPS:], depths[-30:]
    assert len(poses) > 2 * POSE_FPS * 0.9 and len(depths) > 20, f"{len(poses)} poses, {len(depths)} depth frames"
    check.equal({d for _, d in poses[-POSE_FPS:]}, {expected}, "pose timestamp domains")
    check.equal({d for _, d in depths}, {expected}, "depth timestamp domains")
    pose_times = sorted(t for t, _ in poses)
    gaps = []
    for t, _ in depths:
        i = bisect.bisect_left(pose_times, t)
        gaps.append(min(abs(t - pose_times[j]) for j in (i - 1, i) if 0 <= j < len(pose_times)))
    log.info(f"depth to nearest pose: max {max(gaps):.1f} ms, last depth - last pose {depths[-1][0] - pose_times[-1]:.1f} ms")
    # A pose comes every 5 ms; the pose marks the motion, the depth frame its start of frame
    check.less(max(gaps), 1000 / 30, "ms from a depth frame to the nearest pose")


@pytest.mark.device_type_exclude("GMSL")   # the FW refuses Occupancy with the pose
def test_pipeline_pose_depth_occupancy(test_device, pose_sensor):
    """The pipeline opens the pose alone first, then depth, then Occupancy, which needs depth open."""
    dev, ctx = test_device
    if not occupancy_profile(dev, pose_sensor):
        pytest.skip("No Occupancy stream to join the pose")
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.pose, rs.format.six_dof, POSE_FPS)
    cfg.enable_stream(rs.stream.depth, 848, 480, rs.format.z16, 30)
    cfg.enable_stream(rs.stream.occupancy)
    seen = set()

    def on_frame(f):
        for g in (f.as_frameset() if f.is_frameset() else [f]):
            seen.add(g.get_profile().stream_type())

    pipe = rs.pipeline(ctx)
    pipe.start(cfg, on_frame)
    try:
        deadline = time.monotonic() + 5
        while len(seen) < 3 and time.monotonic() < deadline:
            time.sleep(0.1)
    finally:
        pipe.stop()
    assert seen == {rs.stream.pose, rs.stream.depth, rs.stream.occupancy}


def test_pipeline_pose_only(test_device, pose_sensor):
    dev, ctx = test_device
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.pose, rs.format.six_dof, POSE_FPS)
    pipe = rs.pipeline(ctx)
    pipe.start(cfg)
    try:
        deadline = time.monotonic() + RUNNING_TIMEOUT
        cov = None
        while time.monotonic() < deadline:
            pf = pipe.wait_for_frames().get_pose_frame()
            assert pf
            cov = pf.get_pose_covariance()
            if cov.valid:
                break
    finally:
        pipe.stop()
    assert cov.valid, "no valid covariance before the timeout"
    # Diagonal of the 6x6 upper triangle: variances are not negative
    for k in (0, 6, 11, 15, 18, 20):
        check.greater_equal(cov.pose[k], 0)


@pytest.mark.known_issue("RSDEV-17207", fw_below="7.63.59017",
                         reason="FW before the fix refuses the pose while depth streams")
def test_pose_while_depth_streams(test_device, pose_sensor):
    """The pose starts while depth streams on the tracker profile, and depth keeps streaming."""
    dev, ctx = test_device
    depth = sensor_named(dev, "Stereo Module")
    depth_frames, poses, depth_at_first_pose = [], [], []
    depth_on, posed = threading.Event(), threading.Event()

    def on_depth(f):
        depth_frames.append(f.get_frame_number())
        depth_on.set()

    def on_pose(f):
        if not poses:
            depth_at_first_pose.append(len(depth_frames))
        poses.append(f.get_frame_number())
        if len(poses) >= POSE_FPS:
            posed.set()

    depth.open(video_profile(depth, rs.stream.depth, 848, 480, 30, rs.format.z16))
    depth.start(on_depth)
    try:
        assert depth_on.wait(5), "no depth frames"
        pose_sensor.open(pose_profile(pose_sensor))
        pose_sensor.start(on_pose)
        try:
            assert posed.wait(5), f"{len(poses)} poses in 5 s while depth streams"
            during = len(depth_frames) - depth_at_first_pose[0]
        finally:
            pose_sensor.stop()
            pose_sensor.close()
    finally:
        depth.stop()
        depth.close()
    # POSE_FPS poses take 1 s, about 30 depth frames
    check.greater(during, 15, "depth frames while the pose streams")


def test_pose_joins_streaming_depth_and_color(test_device, pose_sensor):
    """The pose joins running depth and color without a gap of its own, and leaves them running."""
    dev, ctx = test_device
    require_min_fw_version(dev, rsutils.version("7.63.59017.0"), "the pose joining a running depth")
    counts = {rs.stream.depth: 0, rs.stream.color: 0}

    def on_frame(f):
        counts[f.get_profile().stream_type()] += 1

    # NV12 is the tracker's own color format; some driver versions list only YUYV
    color_formats = {p.format() for p in sensor_named(dev, "RGB Camera").get_stream_profiles()}
    color_format = rs.format.nv12 if rs.format.nv12 in color_formats else rs.format.yuyv
    started = []
    try:
        for name, stream, fmt in (("Stereo Module", rs.stream.depth, rs.format.z16), ("RGB Camera", rs.stream.color, color_format)):
            s = sensor_named(dev, name)
            s.open(video_profile(s, stream, 848, 480, 30, fmt))
            s.start(on_frame)
            started.append(s)
        numbers = [f[0] for f in collect_poses(pose_sensor, 5)]
        assert numbers, "no pose while depth and color stream"
        check.between(len(numbers) / 5, POSE_FPS * 0.9, POSE_FPS * 1.05)
        check.equal(numbers[-1] - numbers[0] + 1, len(numbers), "sequence gaps")
        time.sleep(1)   # the video pauses briefly when the pose stops
        before = dict(counts)
        time.sleep(2)
        for stream, count in before.items():
            check.greater(counts[stream] - count, 30, f"{stream} frames after the pose stopped")
    finally:
        for s in started:
            s.stop()
            s.close()


@pytest.mark.priority(900)
def test_imu_after_pose(test_device, pose_sensor):
    """The host IMU streams again once the pose stops. Runs last: on Linux the IMU stays powered for a few seconds
    after it stops, and the FW refuses tracker mode meanwhile."""
    dev, ctx = test_device
    assert collect_poses(pose_sensor, 1), "no pose"
    motion = sensor_named(dev, "Motion Module")
    assert motion
    gyro = next(p for p in motion.get_stream_profiles() if p.stream_type() == rs.stream.gyro)
    frames = []
    motion.open(gyro)
    motion.start(lambda f: frames.append(f.get_frame_number()))
    try:
        deadline = time.monotonic() + 3   # the first IMU frames take up to ~3 s on Linux
        while not frames and time.monotonic() < deadline:
            time.sleep(0.1)
    finally:
        motion.stop()
        motion.close()
    assert frames, "no gyro frames after the pose stopped"
