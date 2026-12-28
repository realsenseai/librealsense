# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# A software device with a depth sensor and a color sensor, for the post-processing tests that send their own pixels
# and depth units

from contextlib import contextmanager, ExitStack
from types import SimpleNamespace

import pyrealsense2 as rs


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


def depth_and_color(depth_size, color_size, translation, depth_options=None, rotation=None):
    """A Z16 depth sensor and an RGB8 color sensor, with the given depth -> color extrinsics (translation in meters).
    depth_options: {option: value} added to the depth sensor as read-only options.
    rotation: 9 values, none by default."""
    d = SimpleNamespace(dev=rs.software_device())  # the sensors live as long as the device
    d.depth_sensor = d.dev.add_sensor("Depth")
    for option, value in (depth_options or {}).items():
        d.depth_sensor.add_read_only_option(option, value)
    d.color_sensor = d.dev.add_sensor("Color")
    d.depth_profile = add_stream(d.depth_sensor, rs.stream.depth, 0, rs.format.z16, 2, *depth_size)
    d.color_profile = add_stream(d.color_sensor, rs.stream.color, 1, rs.format.rgb8, 3, *color_size)
    extrinsics = rs.extrinsics()
    extrinsics.rotation = list(rotation or [1, 0, 0, 0, 1, 0, 0, 0, 1])
    extrinsics.translation = list(translation)
    d.depth_profile.register_extrinsics_to(d.color_profile, extrinsics)
    return d


@contextmanager
def streaming(d, depth_sink, color_sink):
    """Streams both sensors of a depth_and_color() device into the given sinks while in the with block"""
    with ExitStack() as cleanup:
        for sensor, profile in ((d.depth_sensor, d.depth_profile), (d.color_sensor, d.color_profile)):
            sensor.open(profile)
            cleanup.callback(sensor.close)
        for sensor, sink in ((d.depth_sensor, depth_sink), (d.color_sensor, color_sink)):
            sensor.start(sink)
            cleanup.callback(sensor.stop)
        yield
