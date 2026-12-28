# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pyrealsense2 as rs
import numpy as np

################################################################################################
def _depth_frame(pixels):
    pixels = np.asarray(pixels, dtype=np.uint16)
    height, width = pixels.shape

    intrinsics = rs.intrinsics()
    intrinsics.width = width
    intrinsics.height = height
    intrinsics.ppx = 0
    intrinsics.ppy = 0
    intrinsics.fx = 0
    intrinsics.fy = 0
    intrinsics.model = rs.distortion.none
    intrinsics.coeffs = [0, 0, 0, 0, 0]

    sd = rs.software_device()
    software_sensor = sd.add_sensor("software_sensor")
    software_sensor.add_read_only_option(rs.option.depth_units, 0.001)

    vs = rs.video_stream()
    vs.type = rs.stream.depth
    vs.index = 0
    vs.uid = 0
    vs.width = width
    vs.height = height
    vs.fps = 60
    vs.bpp = 2
    vs.fmt = rs.format.z16
    vs.intrinsics = intrinsics
    software_sensor.add_video_stream(vs)

    profiles = software_sensor.get_stream_profiles()
    depth = profiles[0].as_video_stream_profile()

    sync = rs.syncer()
    software_sensor.open(profiles)
    software_sensor.start(sync)

    frame = rs.software_video_frame()
    frame.pixels = pixels.flatten()
    frame.bpp = 2
    frame.stride = 2 * width
    frame.timestamp = 100.0
    frame.domain = rs.timestamp_domain.hardware_clock
    frame.frame_number = 1
    frame.profile = depth
    software_sensor.on_video_frame(frame)

    return sync.wait_for_frames().get_depth_frame()


def _fill(pixels, mode):
    pixels = np.asarray(pixels, dtype=np.uint16)
    hole_filling = rs.hole_filling_filter()
    hole_filling.set_option(rs.option.holes_fill, mode)
    filtered = hole_filling.process(_depth_frame(pixels))
    return np.asarray(filtered.get_data(), dtype=np.uint16).reshape(pixels.shape)


################################################################################################
def test_hole_filling_nearest_unchanged():
    # Mode 2 (nearest from around) must stay byte-identical to the reference
    # data test_filters_sequence_validation compares against: a hole whose
    # pixel above is also a hole is not filled from its other neighbors.
    pixels = np.array([
        [1000,    0,    0, 1000, 1000],
        [1000,    0,    0, 1000, 1000],
        [1000,  700,    0, 1000, 1000],
        [1000,  800,  600, 1000, 1000],
        [1000, 1000, 1000, 1000, 1000],
    ], dtype=np.uint16)

    result = _fill(pixels, 2)
    assert result[1, 2] == 0
    assert result[2, 2] == 0


################################################################################################
def test_hole_filling_bounded_farest():
    # Mode 3 (farest from around, bounded) fills a hole even when the pixel
    # above it is also a hole, taking the farthest valid neighbor.
    pixels = np.full((5, 40), 1000, dtype=np.uint16)
    pixels[1, 20] = 0
    pixels[2, 20] = 0
    pixels[2, 21] = 2000

    result = _fill(pixels, 3)
    assert result[2, 20] == 2000
    assert result[1, 20] == 2000


def test_hole_filling_bounded_spread_limit():
    # A fill may spread at most 16 pixels from a measured pixel.
    pixels = np.zeros((3, 60), dtype=np.uint16)
    pixels[1, 0:16] = 1000

    result = _fill(pixels, 3)
    assert result[1, 31] == 1000  # 16 pixels from the last measured pixel
    assert result[1, 32] == 0     # 17 pixels away: out of reach


def test_hole_filling_bounded_isolated_noise():
    # Measured pixels before the first run of 16 consecutive valid pixels in
    # their row are kept, but must not seed a fill.
    pixels = np.zeros((3, 60), dtype=np.uint16)
    pixels[1, 0] = 500            # isolated left-edge noise
    pixels[1, 21:37] = 1000       # first run of 16 consecutive valid pixels

    result = _fill(pixels, 3)
    assert result[1, 0] == 500    # kept as measured
    assert result[1, 2] == 0      # not filled from the isolated pixel
    assert result[1, 20] == 1000  # filled from the valid run


def test_hole_filling_bounded_no_valid_neighbor():
    # With no eligible source pixel, holes stay empty and measured pixels
    # are left untouched.
    pixels = np.zeros((3, 40), dtype=np.uint16)
    pixels[1, 10] = 700

    result = _fill(pixels, 3)
    assert result[1, 10] == 700
    assert np.count_nonzero(result) == 1


def test_hole_filling_bounded_disparity():
    # In disparity, farthest means the smallest disparity value.
    pixels = np.full((5, 40), 1000, dtype=np.uint16)
    depth = _depth_frame(pixels)

    disparity = np.full((5, 40), 64.0, dtype=np.float32)
    disparity[2, 20] = 0.0
    disparity[2, 21] = 32.0  # farther than its 64.0 neighbors

    captured = {}

    def make_disparity(frame, source):
        profile = frame.get_profile().as_video_stream_profile()
        out = source.allocate_video_frame(profile, frame, 4, 40, 5, 160,
                                          rs.extension.disparity_frame)
        # The disparity frame is allocated on the depth profile, so view its
        # buffer explicitly as float32 disparity values.
        data = np.frombuffer(out.get_data(), dtype=np.float32).reshape(5, 40)
        data[:] = disparity
        source.frame_ready(out)

    block = rs.processing_block(make_disparity)
    block.start(lambda frame: captured.setdefault('frame', frame))
    block.invoke(depth)

    hole_filling = rs.hole_filling_filter()
    hole_filling.set_option(rs.option.holes_fill, 3)
    filtered = hole_filling.process(captured['frame'])
    result = np.frombuffer(filtered.get_data(), dtype=np.float32).reshape(5, 40)
    assert result[2, 20] == 32.0


def test_hole_filling_bounded_after_decimation():
    # The 16-pixel limits are fixed and do not scale with resolution, so
    # after decimation they cover a larger part of the image: with magnitude
    # 2, the 32 measured columns become 16, and the fill still spreads a
    # full 16 (decimated) pixels beyond them.
    pixels = np.zeros((8, 128), dtype=np.uint16)
    pixels[:, 0:32] = 1000

    decimation = rs.decimation_filter()
    decimation.set_option(rs.option.filter_magnitude, 2)
    decimated = decimation.process(_depth_frame(pixels)).as_video_frame()
    assert (decimated.get_width(), decimated.get_height()) == (64, 4)

    hole_filling = rs.hole_filling_filter()
    hole_filling.set_option(rs.option.holes_fill, 3)
    filtered = hole_filling.process(decimated).as_video_frame()
    result = np.asarray(filtered.get_data(), dtype=np.uint16).reshape(4, 64)
    assert result[1, 31] == 1000  # 16 decimated pixels past the last measured
    assert result[1, 32] == 0     # 17 away: out of reach
