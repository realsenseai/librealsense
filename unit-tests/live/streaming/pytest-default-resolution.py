# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs

pytestmark = [
    pytest.mark.device_each("D457", "D430"),
    pytest.mark.device_type("GMSL"),
]


@pytest.mark.parametrize("all_streams, infrared", [(False, {1}), (True, {1, 2})], ids=["depth-infrared", "all-streams"])
def test_infrared_resolves_to_default_depth_resolution(test_device, all_streams, infrared):
    dev, ctx = test_device
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    if all_streams:
        cfg.enable_all_streams()
    else:
        cfg.enable_stream(rs.stream.depth)
        cfg.enable_stream(rs.stream.infrared)

    streams = cfg.resolve(rs.pipeline_wrapper(rs.pipeline(ctx))).get_streams()
    video = [p.as_video_stream_profile() for p in streams if p.is_video_stream_profile()]
    assert {p.stream_index() for p in video if p.stream_type() == rs.stream.infrared} == infrared
    assert {(p.width(), p.height(), p.fps()) for p in video} == {(640, 480, 30)}
