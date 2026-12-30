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
    # above it is also a hole, taking the farthest of the five neighbors
    # modes 1 and 2 use (top-left, top, left, bottom-left, bottom). The
    # farther pixel to the right is not one of them, so it is not used.
    pixels = np.full((5, 40), 1000, dtype=np.uint16)
    pixels[1, 20] = 0
    pixels[2, 20] = 0
    pixels[2, 21] = 2000

    result = _fill(pixels, 3)
    assert result[2, 20] == 1000
    assert result[1, 20] == 1000


def test_hole_filling_bounded_spread_limit():
    # A fill may spread at most 16 pixels from a measured pixel. The
    # measured block is tall enough that its pixels pass the 40%-of-41x41
    # source-density check.
    pixels = np.zeros((41, 60), dtype=np.uint16)
    pixels[:, 0:16] = 1000

    result = _fill(pixels, 3)
    assert result[20, 31] == 1000  # 16 pixels from the last measured pixel
    assert result[20, 32] == 0     # 17 pixels away: out of reach


def test_hole_filling_bounded_isolated_noise():
    # Measured pixels before the first run of 16 consecutive source pixels
    # in their row are kept, but must not seed a fill. The measured block
    # is tall and wide enough to pass the source-density check.
    pixels = np.zeros((41, 60), dtype=np.uint16)
    pixels[20, 0] = 500           # isolated left-edge noise
    pixels[:, 21:53] = 1000       # first run of source pixels starts at 21

    result = _fill(pixels, 3)
    assert result[20, 0] == 500    # kept as measured
    assert result[20, 2] == 0      # not filled from the isolated pixel
    assert result[20, 20] == 1000  # filled from the valid run


def test_hole_filling_bounded_wide_noise_patch():
    # A noise patch wider than 16 pixels in an otherwise empty area must
    # not seed a fill: none of its pixels has 40% valid depth in the
    # 41x41 window around it, so it keeps its values and fills nothing,
    # even though its rows contain a run of more than 16 measured pixels.
    pixels = np.zeros((41, 80), dtype=np.uint16)
    pixels[18:23, 28:52] = 500    # 24 pixels wide, 5 tall

    result = _fill(pixels, 3)
    assert np.array_equal(result, pixels)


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
    disparity[2, 19] = 32.0  # farther than its 64.0 neighbors (left neighbor)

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


################################################################################################
def test_hole_filling_bounded_foreground_beside_gap():
    # A foreground object beside a gap must not grow into it: away from the
    # left edge the fill comes from the five neighbors modes 1 and 2 use,
    # farthest wins, so the background fills the gap.
    pixels = np.full((7, 60), 2000, dtype=np.uint16)  # background
    pixels[:, 33] = 700                               # foreground object
    pixels[2:5, 30:33] = 0                            # gap beside it

    result = _fill(pixels, 3)
    assert np.all(result[2:5, 30:33] == 2000)


################################################################################################
def test_hole_filling_bounded_left_edge_widths_and_noise():
    # The left-edge start follows each row's first run of 16 source pixels,
    # so rows with wider gaps start filling further right. Noise inside a
    # gap is kept but never used as a fill source. The two measured bands
    # are 41 rows tall so their interior pixels pass the source-density
    # check, and more than 16 rows apart so neither can fill the other's
    # gap.
    pixels = np.zeros((120, 80), dtype=np.uint16)
    pixels[0:41, 20:] = 1000    # narrow gap: start at column 20
    pixels[20, 2] = 500         # noise inside the gap
    pixels[79:120, 40:] = 1000  # wide gap: start at column 40
    pixels[99, 10] = 600        # noise inside the gap

    result = _fill(pixels, 3)
    assert result[20, 4] == 1000   # 16 pixels left of the start: filled
    assert result[20, 3] == 0      # 17 away, and the noise must not seed it
    assert result[20, 2] == 500    # noise kept as measured
    assert result[99, 24] == 1000  # 16 pixels left of this row's start
    assert result[99, 23] == 0
    assert result[99, 11] == 0     # not filled from the adjacent noise
    assert result[99, 10] == 600   # noise kept as measured
    assert result[60, 30] == 0     # out of reach of both measured bands
