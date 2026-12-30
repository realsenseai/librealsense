# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import subprocess
import sys
import threading

import numpy as np
import pytest
import pyrealsense2 as rs
import time
from pytest_check import check
from rspy.timer import Timer


def prepare_video_stream(width, height, bpp):
    depth_intrinsics = rs.intrinsics()
    depth_intrinsics.width = width
    depth_intrinsics.height = height
    depth_intrinsics.ppx = width / 2
    depth_intrinsics.ppy = height / 2
    depth_intrinsics.fx = width
    depth_intrinsics.fy = height
    depth_intrinsics.model = rs.distortion.brown_conrady
    depth_intrinsics.coeffs = [0, 0, 0, 0, 0]

    vs = rs.video_stream()
    vs.type = rs.stream.depth
    vs.index = 0
    vs.uid = 0
    vs.width = width
    vs.height = height
    vs.fps = 60
    vs.bpp = bpp
    vs.fmt = rs.format.z16
    vs.intrinsics = depth_intrinsics
    return vs


def prepare_motion_stream():
    motion_intrinsics = rs.motion_device_intrinsic()
    motion_intrinsics.data = [[1.0] * 4] * 3
    motion_intrinsics.noise_variances = [2, 2, 2]
    motion_intrinsics.bias_variances = [3, 3, 3]

    motion_stream = rs.motion_stream()
    motion_stream.type = rs.stream.accel
    motion_stream.index = 0
    motion_stream.uid = 1
    motion_stream.fps = 200
    motion_stream.fmt = rs.format.motion_raw
    motion_stream.intrinsics = motion_intrinsics

    return motion_stream


def prepare_extrinsics():
    extrinsics = rs.extrinsics()
    extrinsics.rotation = [1, 0, 0, 0, 1, 0, 0, 0, 1]
    extrinsics.translation = [0.1, 0.2, 0.3]
    return extrinsics


def prepare_depth_frame(video_frame, width, bpp, depth_stream_profile):
    video_frame.bpp = bpp
    video_frame.stride = width*bpp
    video_frame.domain = rs.timestamp_domain.hardware_clock
    video_frame.profile = depth_stream_profile.as_video_stream_profile()
    return video_frame


def prepare_motion_frame(motion_frame, motion_frame_data, motion_stream_profile):
    motion_frame.data = motion_frame_data
    motion_frame.domain = rs.timestamp_domain.hardware_clock
    motion_frame.profile = motion_stream_profile.as_motion_stream_profile()
    return motion_frame


def record_frames(filename, sd, sync, video_frame, motion_frame, sensor, stream_profiles, pixels, frame_count):
    recorder = rs.recorder(filename, sd)
    sensor.open(stream_profiles)
    sensor.start(sync)

    try:
        for i in range(frame_count):
            video_frame.frame_number = motion_frame.frame_number = i
            video_frame.timestamp = 10000 + i * 1000.0 / video_frame.profile.fps()
            motion_frame.timestamp = 20000 + i * 1000.0 / motion_frame.profile.fps()
            # The SDK takes ownership of the video pixels on each submission.
            video_frame.pixels = pixels
            sensor.on_video_frame(video_frame)
            sensor.on_motion_frame(motion_frame)
    finally:
        sensor.stop()
        sensor.close()

    recorder.pause()
    recorder = None


def compare_frames(recorded_depth, recorded_accel, pixels, video_frame, motion_frame, motion_frame_data):
    recorded_depth_data = np.hstack(np.asarray(recorded_depth.as_depth_frame().get_data())).view(dtype=np.uint8)
    for (i, pixel) in enumerate(pixels):
        check.equal(pixel, recorded_depth_data[i])

    check.equal(video_frame.frame_number, recorded_depth.get_frame_number())
    check.equal(video_frame.domain, recorded_depth.get_frame_timestamp_domain())
    check.equal(video_frame.timestamp, recorded_depth.get_timestamp())


    recorded_accel_data = recorded_accel.as_motion_frame().get_motion_data()
    check.equal(motion_frame_data.x, recorded_accel_data.x)
    check.equal(motion_frame_data.y, recorded_accel_data.y)
    check.equal(motion_frame_data.z, recorded_accel_data.z)
    check.equal(motion_frame.frame_number, recorded_accel.get_frame_number())
    check.equal(motion_frame.domain, recorded_accel.get_frame_timestamp_domain())
    check.equal(motion_frame.timestamp, recorded_accel.get_timestamp())


def compare_extrinsics(sensor, extrinsics):
    profiles = sensor.get_stream_profiles()
    depth_profile = next((p for p in profiles if p.stream_type() == rs.stream.depth), None)
    accel_profile = next((p for p in profiles if p.stream_type() == rs.stream.accel), None)
    assert depth_profile, "depth profile missing from playback sensor"
    assert accel_profile, "accel profile missing from playback sensor"

    recorded = depth_profile.get_extrinsics_to(accel_profile)
    check.equal(list(recorded.rotation), pytest.approx(list(extrinsics.rotation), abs=1e-5))
    check.equal(list(recorded.translation), pytest.approx(list(extrinsics.translation), abs=1e-5))


def play_frames(filename, pixels, video_frame, motion_frame, motion_frame_data, extrinsics):
    ctx = rs.context()
    player_dev = ctx.load_device(filename)
    player_dev.set_real_time(False)
    player_sync = rs.syncer()
    s = player_dev.query_sensors()[0]
    s.open(s.get_stream_profiles())
    s.start(player_sync)

    fset = rs.frame().as_frameset()
    recorded_depth = rs.frame()
    recorded_accel = rs.frame()

    success, fset = player_sync.try_wait_for_frames()
    while success:
        if fset.first_or_default(rs.stream.depth):
            recorded_depth = fset.first_or_default(rs.stream.depth)
        if fset.first_or_default(rs.stream.accel):
            recorded_accel = fset.first_or_default(rs.stream.accel)
        success, fset = player_sync.try_wait_for_frames()

    compare_frames(recorded_depth, recorded_accel, pixels, video_frame, motion_frame, motion_frame_data)
    compare_extrinsics(s, extrinsics)

    s.stop()
    s.close()


def record_software_device(filename, frame_count=1):
    W = 640
    H = 480
    BPP = 2

    video_frame = rs.software_video_frame()
    motion_frame = rs.software_motion_frame()

    pixels = np.array([100 for i in range(W*H*BPP)], dtype=np.uint8)
    motion_frame_data = rs.vector()
    motion_frame_data.x = 1.0
    motion_frame_data.y = 2.0
    motion_frame_data.z = 3.0

    sd = rs.software_device()
    sensor = sd.add_sensor("Synthetic")

    vs = prepare_video_stream(W, H, BPP)
    depth_stream_profile = sensor.add_video_stream(vs).as_video_stream_profile()

    motion_stream = prepare_motion_stream()
    motion_stream_profile = sensor.add_motion_stream(motion_stream)

    extrinsics = prepare_extrinsics()
    depth_stream_profile.register_extrinsics_to(motion_stream_profile, extrinsics)

    sync = rs.syncer()
    stream_profiles = [depth_stream_profile, motion_stream_profile]

    video_frame = prepare_depth_frame(video_frame, W, BPP, depth_stream_profile)
    motion_frame = prepare_motion_frame(motion_frame, motion_frame_data, motion_stream_profile)

    record_frames(filename, sd, sync, video_frame, motion_frame, sensor, stream_profiles, pixels, frame_count)
    return pixels, video_frame, motion_frame, motion_frame_data, extrinsics


################################################################################################
def test_record_software_device(tmp_path):
    filename = str(tmp_path / "recording.db3")
    play_frames(filename, *record_software_device(filename))


@pytest.mark.parametrize("stream_type", [rs.stream.depth, rs.stream.accel])
def test_non_realtime_pipeline_callback(tmp_path, stream_type):
    filename = str(tmp_path / "stream.db3")
    record_software_device(filename, frame_count=3)
    pipe = rs.pipeline()
    config = rs.config()
    config.enable_device_from_file(filename, repeat_playback=False)
    config.enable_stream(stream_type)
    profile = config.resolve(rs.pipeline_wrapper(pipe))
    assert [s.stream_type() for s in profile.get_streams()] == [stream_type]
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
        assert received == [0, 1, 2]
    finally:
        pipe.stop()


@pytest.mark.parametrize("compress", [False, True])
def test_record_segmentation_mask(tmp_path, compress):
    """The segmentation mask and the color next to it survive recording and playback"""
    filename = str(tmp_path / "mask.db3")
    W, H = 640, 360
    color, mask = (rs.stream.color, rs.format.rgb8), (rs.stream.segmentation, rs.format.y8)
    streams = ((color, 3), (mask, 1))

    def pixels(bpp, i):
        return (np.arange(W * H * bpp) // 7 + i).astype(np.uint8) % 4  # the mask holds class labels, 0 to 3

    sd = rs.software_device()
    sensor = sd.add_sensor("Synthetic")
    profiles = []
    for uid, ((stream, fmt), bpp) in enumerate(streams):
        vs = prepare_video_stream(W, H, bpp)
        vs.type, vs.fmt, vs.uid, vs.fps = stream, fmt, uid, 15
        profiles.append((sensor.add_video_stream(vs), bpp))

    recorder = rs.recorder(filename, sd, compress)
    sensor.open([p for p, _ in profiles])
    sensor.start(lambda f: None)
    try:
        for i in range(3):
            for profile, bpp in profiles:
                frame = prepare_depth_frame(rs.software_video_frame(), W, bpp, profile)
                frame.pixels, frame.frame_number, frame.timestamp = pixels(bpp, i), i, 10000 + i * 1000 / 15
                sensor.on_video_frame(frame)
    finally:
        sensor.stop()
        sensor.close()
    recorder.pause()
    recorder = None

    player = rs.context().load_device(filename)
    player.set_real_time(False)
    s = player.query_sensors()[0]
    played = {color: [], mask: []}

    def on_frame(f):
        p = f.get_profile()
        played[(p.stream_type(), p.format())].append((f.get_frame_number(), p.stream_index(), p.fps(), bytes(f.get_data())))

    s.open(s.get_stream_profiles())
    s.start(on_frame)
    try:
        timer = Timer(5)
        timer.start()
        while min(map(len, played.values())) < 3 and not timer.has_expired():
            time.sleep(0.01)
    finally:
        s.stop()
        s.close()
    for stream, bpp in streams:
        assert played[stream] == [(i, 0, 15, pixels(bpp, i).tobytes()) for i in range(3)], f"{stream[0]} differs"


def test_config_releases_the_device_last(tmp_path):
    """The device waits for its running callback, which needs the GIL"""
    filename = str(tmp_path / "recording.db3")
    record_software_device(filename)
    code = """
import sys, threading, time
import pyrealsense2 as rs
pipe = rs.pipeline()
config = rs.config()
config.enable_device_from_file(sys.argv[1], repeat_playback=False)
sensor = config.resolve(rs.pipeline_wrapper(pipe)).get_device().query_sensors()[0]
in_callback = threading.Event()
def on_frame(frame):
    in_callback.set()
    time.sleep(0.5)
sensor.open(sensor.get_stream_profiles())
sensor.start(on_frame)
assert in_callback.wait(5)
del sensor, pipe
del config
"""
    # In another process, because a hang can't be interrupted
    subprocess.run([sys.executable, "-c", code, filename], timeout=20, check=True)


def test_stop_right_after_start(tmp_path):
    """Stopping a playback sensor right after start leaves playback stopped"""
    filename = str(tmp_path / "recording.db3")
    record_software_device(filename)
    ctx = rs.context()
    for _ in range(30):
        dev = ctx.load_device(filename)
        s = dev.query_sensors()[0]
        s.open(s.get_stream_profiles())
        s.start(rs.frame_queue(1))
        s.stop()
        timer = Timer(2)  # a stop that was processed in order still takes a moment to show
        timer.start()
        while dev.as_playback().current_status() == rs.playback_status.playing and not timer.has_expired():
            time.sleep(0.01)
        assert dev.as_playback().current_status() != rs.playback_status.playing
        s.close()
        s = dev = None
        ctx.unload_device(filename)
################################################################################################
