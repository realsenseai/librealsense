# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pytest
import pyrealsense2 as rs

import sw_depth_color as sw

WIDTH, HEIGHT = 640, 480
COLOR_WIDTH, COLOR_HEIGHT = 320, 240
SHIFT_PX = 20


@pytest.fixture
def send_frames(request):
    color_width, color_height, shift_px = request.param
    # At 1 m, the shift in pixels equals the translation in meters times fx (WIDTH).
    d = sw.depth_and_color((WIDTH, HEIGHT), (color_width, color_height), (shift_px / WIDTH, 0, 0))
    sync = rs.syncer()

    def send(depth, color, index, depth_units=0.001):
        d.depth_sensor.on_video_frame(sw.make_frame(d.depth_profile, depth, 2, WIDTH, index, depth_units))
        d.color_sensor.on_video_frame(sw.make_frame(d.color_profile, color, 3, color_width, index))
        return sync.wait_for_frames()

    with sw.streaming(d, sync, sync):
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
