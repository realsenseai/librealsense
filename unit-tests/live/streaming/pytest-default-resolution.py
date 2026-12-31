# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)

pytestmark = [pytest.mark.device_each("D400*")]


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
