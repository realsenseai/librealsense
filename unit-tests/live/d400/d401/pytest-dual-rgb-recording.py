# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# A raw Color 1 + Color 2 recording must play back rectified as live. The recording has no IR, which cannot stream
# together with them, so the firmware's rectified camera (the IR's Krect) and each eye's rotation to the IR are
# recorded with the filter.

import numpy as np
import pytest
import pyrealsense2 as rs
import d401_helper as helper
from d401_helper import COLOR1, COLOR2, IR1

pytestmark = [pytest.mark.device_each( "D401", "D405" )]

FILTER = "RGB Rectification"
FRAMES = 5   # compared per eye


@pytest.fixture( scope="module", autouse=True )
def require_dual_rgb( test_device ):
    dev, _ = test_device
    helper.skip_without_color2( dev )


def rectification_filter( sensor ):
    filters = [f for f in sensor.get_recommended_filters() if f.get_info( rs.camera_info.name ) == FILTER]
    assert len( filters ) == 1, f"{len( filters )} {FILTER} filters on {sensor.get_info( rs.camera_info.name )}"
    return filters[0]


def record( dev, file_name, w, h ):
    recorder = rs.recorder( file_name, dev )
    sensor = recorder.first_depth_sensor()
    profiles = [helper.require_profile( sensor, key, rs.format.rgb8, w, h ) for key in ( COLOR1, COLOR2 )]
    numbers, _ = helper.stream( recorder, profiles, duration=2 )
    for key in ( COLOR1, COLOR2 ):
        assert numbers.get( key ), f"No {key[0]} {key[1]} frames to record"


def played_frames( sensor, playback ):
    """The recorded frames, until there are enough of each eye"""
    playback.set_real_time( False )
    q = rs.frame_queue( 64, keep_frames=True )
    frames = []
    sensor.open( sensor.get_stream_profiles() )
    try:
        sensor.start( q )
        try:
            while min( [sum( f.get_profile().stream_index() == i for f in frames ) for i in ( 1, 2 )] ) < FRAMES:
                frames.append( q.wait_for_frame( 5000 ) )
        finally:
            sensor.stop()
    finally:
        sensor.close()
    return frames


def check_playback_rectifies_as_live( dev, ctx, file_name, w, h ):
    live = dev.first_depth_sensor()
    record( dev, file_name, w, h )
    playback = ctx.load_device( file_name )
    try:
        sensor = playback.first_depth_sensor()
        assert not any( p.stream_type() == rs.stream.infrared for p in sensor.get_stream_profiles() )
        ir = helper.require_profile( live, IR1, rs.format.y8, w, h ).as_video_stream_profile().get_intrinsics()
        # Both filters get the same recorded frames: one has the camera, the other only the recording
        live_filter, played_filter = rectification_filter( live ), rectification_filter( sensor )
        frames = played_frames( sensor, playback )
        for index in ( 1, 2 ):   # the filters pass frames through until they have seen both eyes
            first = next( f for f in frames if f.get_profile().stream_index() == index )
            live_filter.process( first )
            played_filter.process( first )
        for frame in frames:
            index = frame.get_profile().stream_index()
            expected, rectified = live_filter.process( frame ), played_filter.process( frame )
            k = rectified.get_profile().as_video_stream_profile().get_intrinsics()
            assert ( k.fx, k.fy, k.ppx, k.ppy ) == pytest.approx( ( ir.fx, ir.fy, ir.ppx, ir.ppy ), abs=1e-3 ), \
                f"Color {index} is not rectified into the IR's camera in playback"
            pixels = np.asanyarray( rectified.get_data() )
            assert not np.array_equal( pixels, np.asanyarray( frame.get_data() ) )
            assert np.array_equal( pixels, np.asanyarray( expected.get_data() ) ), f"Color {index} differs from live"
    finally:
        sensor = None
        playback = None
        ctx.unload_device( file_name )


def test_playback_rectifies_as_live( test_device, tmp_path ):
    dev, ctx = test_device
    check_playback_rectifies_as_live( dev, ctx, str( tmp_path / "dual-rgb.db3" ), 640, 480 )


@pytest.mark.context( "weekly" )
@pytest.mark.parametrize( "w,h", [( 1280, 720 ), ( 848, 480 )] )
def test_playback_rectifies_as_live_other_resolutions( test_device, tmp_path, w, h ):
    dev, ctx = test_device
    check_playback_rectifies_as_live( dev, ctx, str( tmp_path / "dual-rgb.db3" ), w, h )
