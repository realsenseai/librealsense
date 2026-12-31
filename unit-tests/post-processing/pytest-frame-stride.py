# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs

import sw_depth_color as sw

WIDTH, HEIGHT = 64, 48
BPP = 2
PACKED_STRIDE = WIDTH * BPP
PADDED_STRIDES = (PACKED_STRIDE + 1, PACKED_STRIDE + 16)
PIXELS = (1000 + np.arange(HEIGHT)[:, None] * 100 + np.arange(WIDTH)[None, :]).astype(np.uint16)


def packed_bytes(pixels):
    return pixels.astype(pixels.dtype.newbyteorder("<"), copy=False).tobytes()


def padded_bytes(pixels, stride):
    raw = np.ascontiguousarray(pixels).view(np.uint8).reshape(pixels.shape[0], -1)
    row_bytes = raw.shape[1]
    buffer = bytearray(stride * pixels.shape[0])
    for y in range(pixels.shape[0]):
        buffer[y * stride:y * stride + row_bytes] = raw[y].tobytes()
        if stride > row_bytes:
            buffer[y * stride + row_bytes:(y + 1) * stride] = b"\xAA" * (stride - row_bytes)
    return bytes(buffer)


def software_frame(profile, pixels, stride, bpp, index, depth_units=0.001):
    row_bytes = pixels.shape[1] * bpp
    frame = rs.software_video_frame()
    frame.pixels = packed_bytes(pixels) if stride == row_bytes else padded_bytes(pixels, stride)
    frame.bpp = bpp
    frame.stride = stride
    frame.timestamp = index * 33.0
    frame.frame_number = index
    frame.domain = rs.timestamp_domain.system_time
    frame.profile = profile.as_video_stream_profile()
    frame.depth_units = depth_units
    return frame


def frame_data(frame):
    data = np.ascontiguousarray(np.asanyarray(frame.get_data()))
    if frame.get_profile().format() == rs.format.distance:
        video = frame.as_video_frame()
        return data.view(np.float32).reshape(video.get_height(), video.get_width())
    return data


def assert_same(actual, expected, message):
    if not np.array_equal(actual, expected):
        first = tuple(int(v) for v in np.argwhere(actual != expected)[0])
        pytest.fail(f"{message}: first={list(first)} expected={expected[first].tolist()} actual={actual[first].tolist()}")


def color_image():
    color = np.zeros((HEIGHT, WIDTH, 3), dtype=np.uint8)
    y, x = np.mgrid[0:HEIGHT, 0:WIDTH]
    color[..., 0] = (x * 3 + y * 5) % 256
    color[..., 1] = (x * 7 + y * 2 + 17) % 256
    color[..., 2] = (x + y * 11 + 91) % 256
    return color


@pytest.fixture
def publish_depth():
    device = rs.software_device()
    sensor = device.add_sensor("Stereo Module")
    sensor.add_read_only_option(rs.option.depth_units, 0.001)
    sensor.add_read_only_option(rs.option.stereo_baseline, 50.0)
    profile = sw.add_stream(sensor, rs.stream.depth, 0, rs.format.z16, BPP, WIDTH, HEIGHT)
    queue = rs.frame_queue(30, True)
    sensor.open(profile)
    sensor.start(queue)

    def publish(pixels, stride, index=1):
        sensor.on_video_frame(software_frame(profile, pixels, stride, BPP, index))
        return queue.wait_for_frame(5000).as_depth_frame()

    try:
        yield publish
    finally:
        sensor.stop()
        sensor.close()


@pytest.fixture
def publish_depth_color():
    device = sw.depth_and_color((WIDTH, HEIGHT), (WIDTH, HEIGHT), (4.0 / WIDTH, 0, 0),
                               {rs.option.depth_units: 0.001, rs.option.stereo_baseline: 50.0})
    sync = rs.syncer()
    frame_number = 0

    def publish(depth, depth_stride, color, color_stride):
        nonlocal frame_number
        for _ in range(8):
            frame_number += 1
            device.depth_sensor.on_video_frame(software_frame(device.depth_profile, depth, depth_stride, BPP, frame_number))
            device.color_sensor.on_video_frame(software_frame(device.color_profile, color, color_stride, 3, frame_number))
            frames = sync.wait_for_frames()
            if frames.size() == 2:
                return frames
        raise AssertionError("syncer never produced a depth + color frameset")

    with sw.streaming(device, sync, sync):
        yield publish


def test_units_transform_uses_padded_depth_rows(publish_depth):
    expected = frame_data(rs.units_transform().process(publish_depth(PIXELS, PACKED_STRIDE))).copy()
    assert np.array_equal(expected, PIXELS * np.float32(0.001))
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        assert depth.get_stride_in_bytes() == stride
        got = frame_data(rs.units_transform().process(depth))
        assert_same(got, expected, f"stride {stride}")


def test_threshold_uses_padded_depth_rows(publish_depth):
    pixels = PIXELS.copy()
    pixels[::5] = 50          # 0.05 m, below the 0.1 m minimum
    pixels[1::7] = 5000       # 5 m, above the 4 m maximum
    threshold = rs.threshold_filter(0.1, 4.0)
    expected = frame_data(threshold.process(publish_depth(pixels, PACKED_STRIDE))).copy()
    assert np.count_nonzero(expected == 0) > 0
    assert np.count_nonzero(expected) > 0
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(pixels, stride, index)
        out = threshold.process(depth)
        assert out.as_video_frame().get_stride_in_bytes() == PACKED_STRIDE
        got = frame_data(out)
        assert_same(got, expected, f"stride {stride}")


def test_disparity_transform_uses_padded_depth_rows(publish_depth):
    to_disparity = rs.disparity_transform(True)
    to_depth = rs.disparity_transform(False)
    expected = frame_data(to_disparity.process(publish_depth(PIXELS, PACKED_STRIDE))).copy()
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        disparity = to_disparity.process(depth)
        got = frame_data(disparity)
        assert_same(got, expected, f"stride {stride}")
        restored = frame_data(to_depth.process(disparity))
        assert_same(restored, PIXELS, f"stride {stride} round trip")


def test_spatial_filter_uses_padded_depth_rows(publish_depth):
    spatial = rs.spatial_filter()
    expected = frame_data(spatial.process(publish_depth(PIXELS, PACKED_STRIDE))).copy()
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        got = frame_data(spatial.process(depth))
        assert_same(got, expected, f"stride {stride}")


def test_temporal_filter_uses_padded_depth_rows(publish_depth):
    frames = [PIXELS, PIXELS + 30, PIXELS.copy()]
    frames[2][::4] = 0

    def run(stride):
        temporal = rs.temporal_filter()
        temporal.set_option(rs.option.filter_smooth_delta, 100)
        outputs = []
        for index, pixels in enumerate(frames, 1):
            outputs.append(frame_data(temporal.process(publish_depth(pixels, stride, index))).copy())
        return outputs

    expected = run(PACKED_STRIDE)
    for stride in PADDED_STRIDES:
        got = run(stride)
        for index, (reference, actual) in enumerate(zip(expected, got)):
            assert_same(actual, reference, f"stride {stride} frame {index}")


@pytest.mark.parametrize("mode", [0, 1, 2, 3])
def test_hole_filling_uses_padded_depth_rows(publish_depth, mode):
    pixels = PIXELS.copy()
    pixels[5, 2:5] = 0
    pixels[10:12, 20:23] = 0

    def run(stride):
        holes = rs.hole_filling_filter()
        holes.set_option(rs.option.holes_fill, mode)
        return frame_data(holes.process(publish_depth(pixels, stride))).copy()

    expected = run(PACKED_STRIDE)
    assert np.count_nonzero(expected != pixels) > 0
    for stride in PADDED_STRIDES:
        got = run(stride)
        assert_same(got, expected, f"mode {mode} stride {stride}")


def test_decimation_uses_padded_depth_rows(publish_depth):
    decimation = rs.decimation_filter(2)
    expected = frame_data(decimation.process(publish_depth(PIXELS, PACKED_STRIDE))).copy()
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        got = frame_data(decimation.process(depth))
        assert_same(got, expected, f"stride {stride}")


@pytest.mark.parametrize("preset", [0, 1])
def test_colorizer_uses_padded_depth_rows(publish_depth, preset):
    colorizer = rs.colorizer()
    colorizer.set_option(rs.option.visual_preset, preset)
    expected = frame_data(colorizer.process(publish_depth(PIXELS, PACKED_STRIDE))).copy()
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        got = frame_data(colorizer.process(depth))
        assert_same(got, expected, f"preset {preset} stride {stride}")


def test_colorizer_get_color_table_uses_padded_depth_rows(publish_depth):
    colorizer = rs.colorizer()
    expected = colorizer.get_color_table(publish_depth(PIXELS, PACKED_STRIDE))
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        got = colorizer.get_color_table(depth)
        if got != expected:
            first = next(i for i, (a, b) in enumerate(zip(got, expected)) if a != b)
            pytest.fail(f"stride {stride}: first_byte={first} expected={expected[first]} actual={got[first]}")


def test_align_uses_padded_depth_and_color_rows(publish_depth_color):
    color = color_image()
    color_packed_stride = WIDTH * 3
    to_color = rs.align(rs.stream.color)
    to_depth = rs.align(rs.stream.depth)
    reference = publish_depth_color(PIXELS, PACKED_STRIDE, color, color_packed_stride)
    expected_depth = frame_data(to_color.process(reference).get_depth_frame()).copy()
    expected_color = frame_data(to_depth.process(reference).get_color_frame()).copy()
    assert expected_depth.any()
    assert expected_color.any()

    cases = {
        "depth padded": (PADDED_STRIDES[0], color_packed_stride),
        "color padded": (PACKED_STRIDE, color_packed_stride + 5),
        "both padded": (PADDED_STRIDES[1], color_packed_stride + 5),
    }
    for name, (depth_stride, color_stride) in cases.items():
        frames = publish_depth_color(PIXELS, depth_stride, color, color_stride)
        got_depth = frame_data(to_color.process(frames).get_depth_frame())
        got_color = frame_data(to_depth.process(frames).get_color_frame())
        assert_same(got_depth, expected_depth, f"{name} depth")
        assert_same(got_color, expected_color, f"{name} color")


def test_rotation_filter_uses_padded_depth_rows(publish_depth):
    rotation = rs.rotation_filter([rs.stream.depth])
    rotation.set_option(rs.option.rotation, 180)
    expected = np.rot90(PIXELS, 2)

    def process(depth):
        out = rotation.process(depth)
        video = out.as_video_frame()
        raw = np.ascontiguousarray(np.asanyarray(out.get_data()))
        return raw.view(np.uint16).reshape(video.get_height(), video.get_width())

    assert np.array_equal(process(publish_depth(PIXELS, PACKED_STRIDE)), expected)
    for index, stride in enumerate(PADDED_STRIDES, 2):
        depth = publish_depth(PIXELS, stride, index)
        assert np.array_equal(process(depth), expected), f"stride {stride}"
