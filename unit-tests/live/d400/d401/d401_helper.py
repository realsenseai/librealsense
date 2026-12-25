# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Shared helpers for the D401 dual-RGB tests, on GMSL and over USB (named D401 or D405, by its GVD HW type).
# Depth, IR and all color streams live on the depth sensor; the raw Color 1 / Color 2 exist only on FW with
# the raw (CSI pass-through) path.

import time
import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)

FPS = 30
DURATION_S = 4
MIN_RATIO = 0.75   # frames received / frames expected

COLOR0 = (rs.stream.color, 0)   # ISP color
COLOR1 = (rs.stream.color, 1)   # raw dual-RGB, left imager
COLOR2 = (rs.stream.color, 2)   # raw dual-RGB, right imager
DEPTH = (rs.stream.depth, 0)
IR1 = (rs.stream.infrared, 1)
IR2 = (rs.stream.infrared, 2)


def find_profile( sensor, key, fmt, w, h, fps=FPS ):
    """The video profile for stream `key` = (type, index) at w x h @ fps in `fmt`, or None."""
    for p in sensor.get_stream_profiles():
        vp = p.as_video_stream_profile()
        if vp and (p.stream_type(), p.stream_index()) == key and p.format() == fmt \
                and vp.width() == w and vp.height() == h and p.fps() == fps:
            return p
    return None


def need_profile( sensor, key, fmt, w, h, fps=FPS ):
    """The profile, or skip: for profiles that may legitimately be missing on this FW/driver."""
    p = find_profile( sensor, key, fmt, w, h, fps )
    if p is None:
        pytest.skip( f"Device publishes no {key[0]} {key[1]} {w}x{h}@{fps} {fmt}" )
    return p


def require_profile( sensor, key, fmt, w, h, fps=FPS ):
    """The profile, or fail: once the raw path is confirmed, a missing profile is a regression."""
    p = find_profile( sensor, key, fmt, w, h, fps )
    assert p is not None, f"Device publishes no {key[0]} {key[1]} {w}x{h}@{fps} {fmt}"
    return p


def has_color2( sensor ):
    return any( (p.stream_type(), p.stream_index()) == COLOR2 for p in sensor.get_stream_profiles() )


def skip_without_color2( dev ):
    """Skip unless the device publishes Color 2. On GMSL that needs both FW 5.17.4.13+ (the SDK's gate) and a
    MIPI driver exposing the raw format; over USB, FW that advertises the raw pins. Checking the result covers
    all of these, whichever FW/driver version added it. A camera whose FW does not advertise the raw pins skips."""
    if has_color2( dev.first_depth_sensor() ):
        return
    fw = dev.get_info( rs.camera_info.firmware_version ) if dev.supports( rs.camera_info.firmware_version ) else "unknown"
    # Only GMSL devices report a MIPI driver; over USB there is none to mention
    mipi = ( f", MIPI driver {dev.get_info( rs.camera_info.mipi_driver_version )}"
             if dev.supports( rs.camera_info.mipi_driver_version ) else "" )
    pytest.skip( f"No Color 2 profile on FW {fw}{mipi}: raw dual-RGB needs FW with the raw path "
                 f"(GMSL: 5.17.4.13+ and a MIPI driver with the raw format)" )


def stream( sensor, profiles, duration=DURATION_S ):
    """Stream `profiles` for `duration` seconds.

    Returns ({key: [frame numbers in arrival order]}, {key: data size of the first frame}).
    Logs every requested stream's frame count and when its first frame came, and how long each step took, before
    any check runs: a failing check stops at the first bad stream, so the others' counts would be lost.
    """
    numbers = {}
    sizes = {}
    first = {}
    steps = []   # (step, seconds)
    def on_frame( f ):
        p = f.get_profile()
        key = (p.stream_type(), p.stream_index())
        numbers.setdefault( key, [] ).append( f.get_frame_number() )
        sizes.setdefault( key, f.get_data_size() )
        first.setdefault( key, time.monotonic() )
    def timed( step, call ):
        t = time.monotonic()
        try:
            call()
        finally:
            steps.append( (step, time.monotonic() - t) )
    started = None   # when start() was called
    try:
        timed( "open", lambda: sensor.open( profiles ) )
        try:
            started = time.monotonic()
            timed( "start", lambda: sensor.start( on_frame ) )
            try:
                time.sleep( duration )
            finally:
                # Always stop: a stream left open (on GMSL especially) can wedge the camera until a power cycle. Log a
                # stop error instead of raising it, so it can't replace a test failure already propagating.
                try:
                    timed( "stop", sensor.stop )
                except RuntimeError as e:
                    log.error( "sensor.stop() failed: %s", e )
        finally:
            timed( "close", sensor.close )
    finally:
        log.debug( "steps: %s", ", ".join( f"{step} {s:.2f}s" for step, s in steps ) )
        for p in profiles:
            key = (p.stream_type(), p.stream_index())
            vp = p.as_video_stream_profile()
            when = f", first {first[key] - started:.2f}s after start" if key in first and started else ""
            log.debug( "%s %d %s %dx%d: %d frames%s", key[0], key[1], str( p.format() ).split( '.' )[-1],
                       vp.width(), vp.height(), len( numbers.get( key, [] ) ), when )
    return numbers, sizes


def check_rate( numbers, key, fps=FPS, duration=DURATION_S ):
    """Assert the stream delivered at least MIN_RATIO of its expected frames; return the count."""
    got = numbers.get( key, [] )
    assert len( got ) >= fps * duration * MIN_RATIO, f"{key[0]} {key[1]} delivered {len( got )} frames"
    return len( got )
