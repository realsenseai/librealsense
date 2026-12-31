# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
from rspy.stopwatch import Stopwatch
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D457", "D430"),
    pytest.mark.device_type("GMSL"),
]


def test_depth_and_infrared_resolve_to_default_depth(test_device):
    """Depth + infrared requested without a resolution (as rs-depth-quality does) get the default depth resolution."""
    dev, ctx = test_device
    default = next(p.as_video_stream_profile() for p in dev.first_depth_sensor().get_stream_profiles()
                   if p.stream_type() == rs.stream.depth and p.is_default())
    expected = (default.width(), default.height(), default.fps())

    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.depth)
    cfg.enable_stream(rs.stream.infrared)
    resolved = [p.as_video_stream_profile() for p in cfg.resolve(rs.pipeline_wrapper(rs.pipeline(ctx))).get_streams()]
    log.info(f"default depth {expected}, resolved {resolved}")

    assert {p.stream_type() for p in resolved} == {rs.stream.depth, rs.stream.infrared}
    for p in resolved:
        assert (p.width(), p.height(), p.fps()) == expected, f"{p} is not at the default depth resolution"


def check_all_streams_arrive(dev, ctx, cfg, expected_streams):
    """Start once and check that each expected (stream, index) delivers frames, video ones at 640x480."""
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    pipe = rs.pipeline(ctx)
    missing = set(expected_streams)
    pipe.start(cfg)
    try:
        timer = Stopwatch()
        while missing and timer.get_elapsed() < 10:
            for f in pipe.wait_for_frames():
                profile = f.get_profile()
                missing.discard((profile.stream_type(), profile.stream_index()))
                if f.is_video_frame():
                    video = profile.as_video_stream_profile()
                    assert (video.width(), video.height()) == (640, 480), f"{video} is not 640x480"
    finally:
        pipe.stop()
    assert not missing, f"no frames from {missing}"


def test_depth_and_infrared_stream(test_device):
    dev, ctx = test_device
    cfg = rs.config()
    cfg.enable_stream(rs.stream.depth)
    cfg.enable_stream(rs.stream.infrared)
    check_all_streams_arrive(dev, ctx, cfg, [(rs.stream.depth, 0), (rs.stream.infrared, 1)])


@pytest.mark.known_issue("RSDEV-18507", device="D457", reason="no frames when depth starts after color")
def test_enable_all_streams(test_device):
    dev, ctx = test_device
    expected = [(rs.stream.depth, 0), (rs.stream.infrared, 1), (rs.stream.infrared, 2),
                (rs.stream.gyro, 0), (rs.stream.accel, 0)]
    if "D457" in dev.get_info(rs.camera_info.name):
        expected.append((rs.stream.color, 0))
    cfg = rs.config()
    cfg.enable_all_streams()
    check_all_streams_arrive(dev, ctx, cfg, expected)
