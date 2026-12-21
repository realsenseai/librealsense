# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

from contextlib import ExitStack

import numpy as np
import pytest
import pyrealsense2 as rs

WIDTH, HEIGHT = 640, 480
COLOR_WIDTH, COLOR_HEIGHT = 320, 240
SHIFT_PX = 20
SMALL_COLOR_SHIFT_PX = -3   # moves the footprint of depth column 0 one pixel left of the half-size color image
DEPTH_UNITS = 0.001


def make_intrinsics(width, height):
    i = rs.intrinsics()
    i.width, i.height = width, height
    i.ppx, i.ppy = width / 2.0, height / 2.0
    i.fx = i.fy = float(width)
    i.model = rs.distortion.brown_conrady
    i.coeffs = [0, 0, 0, 0, 0]
    return i


def add_stream(sensor, stream_type, uid, fmt, bpp, width, height):
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid, vs.fmt, vs.bpp = stream_type, 0, uid, fmt, bpp
    vs.width, vs.height, vs.fps = width, height, 30
    vs.intrinsics = make_intrinsics(width, height)
    return sensor.add_video_stream(vs)


def make_frame(profile, pixels, bpp, width, index, depth_units=0.001):
    f = rs.software_video_frame()
    f.pixels = pixels.tobytes()
    f.bpp, f.stride = bpp, width * bpp
    f.timestamp, f.frame_number = index * 33, index
    f.domain = rs.timestamp_domain.system_time
    f.profile = profile.as_video_stream_profile()
    f.depth_units = depth_units
    return f


@pytest.fixture
def send_frames(request):
    color_width, color_height, shift_px = request.param
    sw_dev = rs.software_device()
    depth_sensor = sw_dev.add_sensor("Depth")
    color_sensor = sw_dev.add_sensor("Color")
    depth_profile = add_stream(depth_sensor, rs.stream.depth, 0, rs.format.z16, 2, WIDTH, HEIGHT)
    color_profile = add_stream(color_sensor, rs.stream.color, 1, rs.format.rgb8, 3, color_width, color_height)
    extrinsics = rs.extrinsics()
    extrinsics.rotation = [1, 0, 0, 0, 1, 0, 0, 0, 1]
    # At 1 m, the shift in pixels equals the translation in meters times fx (WIDTH).
    extrinsics.translation = [shift_px / WIDTH, 0, 0]
    depth_profile.register_extrinsics_to(color_profile, extrinsics)
    sync = rs.syncer()

    def send(depth, color, index, depth_units=0.001):
        depth_sensor.on_video_frame(make_frame(depth_profile, depth, 2, WIDTH, index, depth_units))
        color_sensor.on_video_frame(make_frame(color_profile, color, 3, color_width, index))
        return sync.wait_for_frames()

    with ExitStack() as cleanup:
        for sensor, profile in ((depth_sensor, depth_profile), (color_sensor, color_profile)):
            sensor.open(profile)
            cleanup.callback(sensor.close)
        for sensor in (depth_sensor, color_sensor):
            sensor.start(sync)
            cleanup.callback(sensor.stop)
        yield send


@pytest.mark.parametrize("send_frames", [(COLOR_WIDTH, COLOR_HEIGHT, 0)], indirect=True)
def test_align_unchanged_after_decimation_toggle(send_frames):
    depth = (500 + np.add.outer(np.arange(HEIGHT), np.arange(WIDTH)) % 1000).astype(np.uint16)
    color = np.full((COLOR_HEIGHT, COLOR_WIDTH, 3), 128, dtype=np.uint8)
    frames = None
    for index in range(10):
        fs = send_frames(depth, color, index)
        if fs.size() == 2:
            frames = fs
    assert frames is not None, "syncer never produced a depth+color frameset"

    align = rs.align(rs.stream.color)
    decimation = rs.decimation_filter()

    def aligned_depth(fs):
        return np.asanyarray(align.process(fs).get_depth_frame().get_data()).copy()

    before = aligned_depth(frames)
    assert before.any(), "aligned depth is empty"
    # filter.process returns a plain frame; wrap it as a composite so align.process accepts it
    aligned_depth(rs.composite_frame(decimation.process(frames)))
    after = aligned_depth(frames)

    assert np.array_equal(before, after), "aligned depth changed after decimation was toggled back off"


@pytest.mark.parametrize("send_frames", [(WIDTH, HEIGHT, SHIFT_PX)], indirect=True)
def test_align_uses_current_depth_units(send_frames):
    to_color = rs.align(rs.stream.color)
    to_depth = rs.align(rs.stream.depth)
    x, y = WIDTH // 2, HEIGHT // 2
    target_x = x + SHIFT_PX
    color = np.zeros((HEIGHT, WIDTH, 3), dtype=np.uint8)
    color[:, target_x - 2:target_x + 3, 0] = 255
    depth = np.zeros((HEIGHT, WIDTH), dtype=np.uint16)

    for index, raw in enumerate((1000, 1000, 2000, 1000), 1):
        depth[:, x - 2:x + 3] = raw
        frames = send_frames(depth, color, index, depth_units=1.0 / raw)
        if index == 1 and frames.size() != 2:
            continue
        assert frames.size() == 2
        aligned_depth = to_color.process(frames).get_depth_frame()
        aligned_color = to_depth.process(frames).get_color_frame()
        assert np.asanyarray(aligned_depth.get_data())[y, target_x] == raw
        assert np.asanyarray(aligned_color.get_data())[y, x, 0] == 255


def reference_color_to_depth(frames, units, shift_px):
    """The generic (non-SIMD) color-to-depth align, for the pinhole intrinsics and x-only extrinsics used here.
    Each depth pixel takes the bottom-right pixel of its footprint on the color image, and is left empty when that
    footprint is not fully inside the color image."""
    depth_frame, color_frame = frames.get_depth_frame(), frames.get_color_frame()
    depth, color = np.asanyarray(depth_frame.get_data()), np.asanyarray(color_frame.get_data())
    depth_intr = depth_frame.profile.as_video_stream_profile().intrinsics
    color_intr = color_frame.profile.as_video_stream_profile().intrinsics
    ys, xs = np.mgrid[0:HEIGHT, 0:WIDTH].astype(np.float64)
    z = depth * units

    def corner(offset):
        x = (xs + offset - depth_intr.ppx) / depth_intr.fx * z + shift_px / WIDTH
        y = (ys + offset - depth_intr.ppy) / depth_intr.fy * z
        u = x / z * color_intr.fx + color_intr.ppx
        v = y / z * color_intr.fy + color_intr.ppy
        return np.trunc(u + 0.5).astype(int), np.trunc(v + 0.5).astype(int)  # as static_cast<int>(p + 0.5f)

    x0, y0 = corner(-0.5)
    x1, y1 = corner(0.5)
    inside = (depth > 0) & (x0 >= 0) & (y0 >= 0) & (x1 < color_intr.width) & (y1 < color_intr.height) \
        & (x1 >= x0) & (y1 >= y0)
    expected = np.zeros((HEIGHT, WIDTH, 3), dtype=np.uint8)
    expected[inside] = color[y1[inside], x1[inside]]
    return expected


# Color at half the depth resolution, shifted so that the footprint of depth column 0 starts one pixel left of the color
# image: the generic and CUDA paths leave that column empty. The SSE and NEON paths lost the top-left corners when
# the color is smaller than depth, and so filled it in.
@pytest.mark.parametrize("send_frames", [(COLOR_WIDTH, COLOR_HEIGHT, SMALL_COLOR_SHIFT_PX)], indirect=True)
def test_align_smaller_color_to_depth(send_frames):
    depth = np.full((HEIGHT, WIDTH), 1000, dtype=np.uint16)
    cy, cx = np.mgrid[0:COLOR_HEIGHT, 0:COLOR_WIDTH]
    color = np.dstack((cx % 256, cy, cx // 256 + 1)).astype(np.uint8)  # every pixel unique and non-zero
    to_depth = rs.align(rs.stream.depth)
    expected = None
    for index in range(1, 4):
        frames = send_frames(depth, color, index, DEPTH_UNITS)
        if index == 1 and frames.size() != 2:
            continue
        assert frames.size() == 2
        if expected is None:
            expected = reference_color_to_depth(frames, DEPTH_UNITS, SMALL_COLOR_SHIFT_PX)
            assert not expected[:, 0].any(), "the test setup must leave depth column 0 outside the color image"
        aligned = np.asanyarray(to_depth.process(frames).get_color_frame().get_data())
        bad = np.argwhere((aligned != expected).any(axis=2))
        assert not len(bad), f"{len(bad)} pixels differ from the generic align, first (y, x): {bad[:5].tolist()}"
