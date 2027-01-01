# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# MJPEG and H.264 color pass through undecoded on D585, over USB and GMSL, in both sensor configurations: the
# dedicated color sensor (3C) and the first color stream of the depth-interface pins (2C). An application can also name
# them as the wire format RGB8 is decoded from; the raw frame size tells which format the camera sent.

import threading
import pytest
import pyrealsense2 as rs
from profiles_helper import profile
from rspy.pytest.device_helpers import require_compressed_frame_size
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.requires(fw="7.62.47425.18412"),   # MS7 FW, where compressed color is published on 2C and 3C
]

W, H, FPS = 1280, 720, 30
FRAMES = 30
HOLD = 6   # frames kept while streaming, more than the SDK hands out without a copy


def color_sensor(dev):
    """The first color stream's index and its sensor."""
    index = 1 if "Dual RGB" in dev.get_info(rs.camera_info.name) else 0   # 2C names its colors Color 1 / Color 2
    sensor = next(s for s in dev.query_sensors()
                  if any(p.stream_type() == rs.stream.color and p.stream_index() == index for p in s.get_stream_profiles()))
    return index, sensor


def check_start(frame, fmt):
    """The frame starts as an encoded one does."""
    head = bytes(frame.get_data())[:8]
    if fmt == rs.format.mjpeg:
        assert head[:2] == b'\xff\xd8', f"JPEG frame does not start with SOI: {head.hex()}"
    else:
        zeros = len(head) - len(head.lstrip(b'\0'))   # Annex B start code; leading zero bytes may precede it
        assert zeros >= 2 and head[zeros:zeros + 1] == b'\1', f"H.264 frame has no start code: {head.hex()}"


def stream_compressed( dev, ctx, fmt, hold=0 ):
    """Streams FRAMES color frames of fmt, keeping the last `hold` of them as a slow application does. Checks each
    one's start and returns their sizes, and whether they are on the GPU."""
    index, sensor = color_sensor(dev)
    profile(sensor, rs.stream.color, index, fmt, W, H, FPS)   # skips where the driver does not publish compressed color

    pipe = rs.pipeline(ctx)
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.color, index, W, H, fmt, FPS)
    pipe.start(cfg)
    sizes, held, on_gpu = [], [], False
    try:
        for i in range(FRAMES):
            color = pipe.wait_for_frames().get_color_frame(index)
            assert color.get_profile().format() == fmt
            check_start(color, fmt)
            on_gpu = bool(rs.gpu_frame(color))
            sizes.append(color.get_data_size())
            assert color.get_frame_metadata(rs.frame_metadata_value.raw_frame_size) == sizes[-1]
            held = (held + [color])[-hold:] if hold else []
        for frame, size in zip(held, sizes[-hold:]):   # later frames did not overwrite a kept one
            check_start(frame, fmt)
            assert frame.get_data_size() == size
    finally:
        held = frame = color = None
        pipe.stop()
    log.debug(f"{fmt} frame sizes: {min(sizes)}..{max(sizes)}, {len(set(sizes))} distinct")
    return sizes, on_gpu


@pytest.mark.parametrize("fmt", [rs.format.mjpeg, rs.format.h264])
def test_compressed_color_passthrough(test_device, fmt):
    dev, ctx = test_device
    stream_compressed(dev, ctx, fmt)


@pytest.mark.parametrize("hold", [0, HOLD])
@pytest.mark.parametrize("fmt", [rs.format.mjpeg, rs.format.h264])
def test_compressed_color_frame_size(test_device, fmt, hold):
    dev, ctx = test_device
    sizes, on_gpu = stream_compressed(dev, ctx, fmt, hold)
    require_compressed_frame_size(dev, on_gpu)
    assert 0 < max(sizes) < W * H, f"{fmt} frames are not compressed: {max(sizes)} bytes"
    if fmt == rs.format.h264:   # IDR and P frames differ in size; a JPEG of a static scene can repeat its size
        assert len(set(sizes)) > 1, f"{fmt} frame sizes should vary, all were {sizes[0]}"


def rgb8_with_mjpeg(dev):
    """The first color stream's sensor and RGB8 profile, which the SDK must also decode from the MJPEG published."""
    index, sensor = color_sensor(dev)
    profile(sensor, rs.stream.color, index, rs.format.mjpeg, W, H, FPS)   # skips where the driver publishes none
    rgb8 = profile(sensor, rs.stream.color, index, rs.format.rgb8, W, H, FPS)
    assert rs.format.mjpeg in sensor.get_wire_formats(rgb8)
    return sensor, rgb8


def check_raw_sizes(wire, sizes):
    """Compressed frames are under the smallest uncompressed size; the others are their own size, give or take row padding."""
    uncompressed = W * H * {rs.format.nv12: 3, rs.format.m420: 3, rs.format.yuyv: 4}.get(wire, 3) // 2
    if wire in (rs.format.mjpeg, rs.format.h264):
        assert all(0 < s < uncompressed for s in sizes), f"{wire}: {sizes}"
    else:   # NV12 and M420 have the same size; YUYV's is a third more
        assert all(uncompressed <= s < uncompressed * 4 // 3 for s in sizes), f"{wire}: {sizes}"


def raw_sizes(sensor, profiles, wires):
    """The raw frame sizes of the first frames of each profile, opened from these wire formats, by stream index."""
    sizes = {p.stream_index(): [] for p in profiles}
    got = threading.Event()

    def on_frame(f):
        index = f.get_profile().stream_index()
        if len(sizes[index]) < 5:
            sizes[index].append(f.get_frame_metadata(rs.frame_metadata_value.raw_frame_size))
        if all(len(s) == 5 for s in sizes.values()):
            got.set()

    sensor.open(profiles, wires)
    try:
        sensor.start(on_frame)
        try:
            assert got.wait(5), f"frames: {sizes}"
        finally:
            sensor.stop()
    finally:
        sensor.close()
    log.debug(f"raw frame sizes from {wires}: {sizes}")
    return sizes


def test_rgb8_wire_formats(test_device):
    dev, _ = test_device
    sensor, rgb8 = rgb8_with_mjpeg(dev)
    wires = sensor.get_wire_formats(rgb8)
    log.info(f"Color RGB8 wire formats: {wires}")
    default = profile(sensor, rs.stream.color, rgb8.stream_index(), wires[0], W, H, FPS)
    assert sensor.get_wire_formats(default) == [wires[0]], "a wire format that is an output too is its own only one"
    with pytest.raises(RuntimeError, match="cannot be converted from Z16, only from"):
        sensor.open(rgb8, rs.format.z16)
        sensor.close()   # reached only if it opened


def test_rgb8_from_each_wire_format(test_device):
    dev, _ = test_device
    sensor, rgb8 = rgb8_with_mjpeg(dev)
    for wire in sensor.get_wire_formats(rgb8):
        check_raw_sizes(wire, raw_sizes(sensor, [rgb8], [wire])[rgb8.stream_index()])


def test_rgb8_wire_format_in_pipeline(test_device):
    dev, ctx = test_device
    sensor, rgb8 = rgb8_with_mjpeg(dev)
    index = rgb8.stream_index()
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.color, index, W, H, rs.format.rgb8, FPS)
    cfg.set_wire_format(rs.stream.color, rs.format.z16)   # for any index; overridden by the exact one
    pipe = rs.pipeline(ctx)
    for wire in (rs.format.mjpeg, rs.format.any):
        cfg.set_wire_format(rs.stream.color, wire, index)
        pipe.start(cfg)
        try:
            color = pipe.wait_for_frames().get_color_frame(index)
            raw_size = color.get_frame_metadata(rs.frame_metadata_value.raw_frame_size)
        finally:
            pipe.stop()
        check_raw_sizes(wire if wire != rs.format.any else sensor.get_wire_formats(rgb8)[0], [raw_size])
    cfg.set_wire_format(rs.stream.color, rs.format.z16, index)   # no profile of the stream is converted from Z16
    with pytest.raises(RuntimeError, match="resolve"):
        pipe.start(cfg)
        pipe.stop()   # reached only if it started


@pytest.mark.device_type_exclude("GMSL")   # both color streams come from one node there, in one format
def test_other_color_stream_keeps_its_default(test_device):
    # On Dual RGB one converter serves Color 1 and 2: naming a wire format for one leaves the other on its default
    dev, _ = test_device
    if "Dual RGB" not in dev.get_info(rs.camera_info.name):
        pytest.skip("Only Dual RGB has two color streams")
    sensor, rgb8 = rgb8_with_mjpeg(dev)
    other = next((p for p in sensor.get_stream_profiles() if p.stream_type() == rs.stream.color and p.stream_index() == 2
                  and p.format() == rs.format.rgb8 and p.fps() == FPS
                  and (p.as_video_stream_profile().width(), p.as_video_stream_profile().height()) == (W, H)), None)
    assert other, "Dual RGB publishes no Color 2 at the size and rate of Color 1"
    sizes = raw_sizes(sensor, [rgb8, other], [rs.format.mjpeg, rs.format.any])
    check_raw_sizes(rs.format.mjpeg, sizes[1])
    check_raw_sizes(sensor.get_wire_formats(other)[0], sizes[2])
