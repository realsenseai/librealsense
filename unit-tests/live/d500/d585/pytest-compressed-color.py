# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# MJPEG and H.264 color pass through undecoded on D585, over USB and GMSL, in both sensor configurations: the
# dedicated color sensor (3C) and the first color stream of the depth-interface pins (2C).

import pytest
import pyrealsense2 as rs
from profiles_helper import profile
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.requires(fw="7.62.47425.18412"),   # MS7 FW, where compressed color is published on 2C and 3C
]

W, H, FPS = 1280, 720, 30
FRAMES = 30


def stream_compressed( dev, ctx, fmt ):
    """Streams FRAMES color frames of fmt, returning the first frame's leading bytes and every frame's size."""
    index = 1 if "Dual RGB" in dev.get_info(rs.camera_info.name) else 0   # 2C names its colors Color 1 / Color 2
    sensor = next(s for s in dev.query_sensors()
                  if any(p.stream_type() == rs.stream.color and p.stream_index() == index for p in s.get_stream_profiles()))
    profile(sensor, rs.stream.color, index, fmt, W, H, FPS)   # skips where the driver does not publish compressed color

    pipe = rs.pipeline(ctx)
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.color, index, W, H, fmt, FPS)
    pipe.start(cfg)
    head, sizes = None, []
    try:
        for i in range(FRAMES):
            color = pipe.wait_for_frames().get_color_frame(index)
            assert color.get_profile().format() == fmt
            if i == 0:
                head = bytes(color.get_data())[:8]
            sizes.append(color.get_data_size())
    finally:
        pipe.stop()
    log.debug(f"{fmt} frame sizes: {min(sizes)}..{max(sizes)}, {len(set(sizes))} distinct")
    return head, sizes


@pytest.mark.parametrize("fmt", [rs.format.mjpeg, rs.format.h264])
def test_compressed_color_passthrough(test_device, fmt):
    dev, ctx = test_device
    head, _ = stream_compressed(dev, ctx, fmt)
    if fmt == rs.format.mjpeg:
        assert head[:2] == b'\xff\xd8', "JPEG frame does not start with SOI"
    else:
        zeros = len(head) - len(head.lstrip(b'\0'))   # Annex B start code; leading zero bytes may precede it
        assert zeros >= 2 and head[zeros:zeros + 1] == b'\1', f"H.264 frame has no start code: {head.hex()}"


@pytest.mark.known_issue("RSDEV-17103", device_type="GMSL",
                         reason="GMSL hands the payload over in a full-raster buffer, so every frame measures width*height")
@pytest.mark.parametrize("fmt", [rs.format.mjpeg, rs.format.h264])
def test_compressed_color_frame_size(test_device, fmt):
    dev, ctx = test_device
    _, sizes = stream_compressed(dev, ctx, fmt)
    assert 0 < max(sizes) < W * H, f"{fmt} frames are not compressed: {max(sizes)} bytes"
    if fmt == rs.format.h264:   # IDR and P frames differ in size; a JPEG of a static scene can repeat its size
        assert len(set(sizes)) > 1, f"{fmt} frame sizes should vary, all were {sizes[0]}"
