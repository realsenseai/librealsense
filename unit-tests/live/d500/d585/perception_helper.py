# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Helpers the D585 Perception tests share: the device fixture, profile lookup and session start / stop.

import time
import pytest
import pyrealsense2 as rs

FRAME_TIMEOUT_S = 5       # first frames of a fresh stream


@pytest.fixture
def device(test_device):
    dev, _ = test_device
    yield dev
    close_sensors( dev )


def close_sensors(dev):
    for s in dev.query_sensors():        # never hand the next test an open sensor
        for close in ( s.stop, s.close ):
            try:
                close()
            except RuntimeError:
                pass                     # not started/open, the normal path
    assert wait_until( lambda: not any( s.get_camera_active_streams() for s in dev.query_sensors() ) ), \
        "the camera still runs streams after close"   # close() returns before the camera stops


def wait_until(check, timeout=3):
    """Polls `check` every 100 ms for up to `timeout` s: open() and close() return before the camera starts or stops the streams."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            if check():
                return True
        except RuntimeError:  # a camera that is not ready yet
            pass
        time.sleep( 0.1 )
    return check()


def perception(dev, stream_type, fmt=None, width=None, fps=None, height=None):
    """(sensor, profile) of a Perception sensor stream, skipping when the device does not expose it there."""
    for s in dev.query_sensors():
        if not s.is_perception_sensor():
            continue   # D585 legacy keeps its Mapping streams on a Depth Mapping Camera
        p = next( ( p for p in s.get_stream_profiles() if p.stream_type() == stream_type and fmt in ( None, p.format() )
                    and fps in ( None, p.fps() ) and width in ( None, p.as_video_stream_profile().width() )
                    and height in ( None, p.as_video_stream_profile().height() ) ), None )
        if p is not None:
            return s, p
    pytest.skip( f"Device has no {stream_type} {fmt or ''} {width or ''} stream" )


def stereo_profile(dev, stream_type, fmt, w, h, fps=30, index=None, sensor=None):
    for p in ( sensor or dev.first_depth_sensor() ).get_stream_profiles():
        vp = p.as_video_stream_profile()
        if p.stream_type() == stream_type and p.format() == fmt and p.fps() == fps and vp \
                and ( vp.width(), vp.height() ) == ( w, h ) and index in ( None, p.stream_index() ):
            return p
    pytest.skip( f"No {stream_type} {fmt} {w}x{h}@{fps}" )


def depth(dev, w, h, fps=30):
    return stereo_profile( dev, rs.stream.depth, rs.format.z16, w, h, fps )


def start(sensor, profiles, frames):
    sensor.open( profiles )
    sensor.start( frames )
    return time.monotonic()


def stop(sensor):
    sensor.stop()
    sensor.close()


def wait_for(got, count):
    """Waits until `got` holds `count` items; fails when they don't arrive in time."""
    assert wait_until( lambda: len( got ) >= count, FRAME_TIMEOUT_S ), f"{len( got )} frames, expected {count}"


def first_frames(sensor, profile, count, keep=lambda f: f):
    """keep(frame) of the first `count` frames of one session; fails when they don't arrive in time."""
    got = []
    start( sensor, profile, lambda f: got.append( keep( f ) ) if len( got ) < count else None )
    try:
        wait_for( got, count )
    finally:
        stop( sensor )
    return got
