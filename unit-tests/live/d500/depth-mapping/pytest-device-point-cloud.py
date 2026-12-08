# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Device point cloud (RS2_STREAM_POINT_CLOUD) on the Perception sensor: frame shape, no texture
# coordinates, FW rejection of conflicting profiles, and streaming compatible Depth
# and point-cloud profiles in both start orders.
# Skips when the FW exposes no PCL profile.

from contextlib import ExitStack, contextmanager
import pytest
import time
import pyrealsense2 as rs
import pyrsutils as rsutils
from pytest_check import check
from rspy.pytest.device_helpers import require_min_fw_version
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),
    pytest.mark.context( "nightly" ),
    pytest.mark.requires( fw="7.61.47150", sensor="Perception" ),  # older FW publishes the PCL profiles but delivers no frames
]

FRAMES_TO_CHECK = 10
TIMEOUT = 5  # [sec]


def mapping_sensor( dev ):
    return next( s for s in dev.query_sensors() if s.is_perception_sensor() )


def pcl_profile( sensor ):
    return next( ( p for p in sensor.profiles if p.stream_type() == rs.stream.point_cloud ), None )


# Depth / point-cloud pairs as (w, h, fps), per sensors_config_mode (0 = 3C, 1 = 2C). The FW admits a point cloud next to
# live Depth only at the same size and a Depth rate that is a whole multiple of the point cloud's.
PAIRS = {
    0: { 'admitted': ( ( 1280, 720, 30 ), ( 1280, 720, 15 ) ),
         'refused': [ ( ( 1280, 720, 30 ), ( 640, 480, 30 ) ) ] },                                  # size
    1: { 'admitted': ( ( 1280, 720, 30 ), ( 1280, 720, 15 ) ),
         'refused': [ ( ( 1280, 720, 30 ), ( 640, 480, 30 ) ), ( ( 1280, 720, 25 ), ( 1280, 720, 15 ) ) ] },  # size, rate
}


def config_mode( dev ):
    depth_sensor = dev.first_depth_sensor()
    return int( depth_sensor.get_option( rs.option.sensors_config_mode ) ) if depth_sensor.supports( rs.option.sensors_config_mode ) else 0


def find_profile( sensor, stream, fmt, w, h, fps ):
    profile = next( ( p.as_video_stream_profile() for p in sensor.profiles
                      if p.stream_type() == stream and p.format() == fmt and p.fps() == fps
                      and p.as_video_stream_profile().width() == w and p.as_video_stream_profile().height() == h ), None )
    assert profile, f"no {stream} {fmt} {w}x{h} @ {fps} profile"
    return profile


def depth_and_pcl( dev, sensor, pair ):
    depth, pcl = pair
    return ( find_profile( dev.first_depth_sensor(), rs.stream.depth, rs.format.z16, *depth ),
             find_profile( sensor, rs.stream.point_cloud, rs.format.xyz32f, *pcl ) )


@pytest.fixture
def pcl( test_device ):
    dev, _ = test_device
    sensor = mapping_sensor( dev )
    profile = pcl_profile( sensor )
    if not profile:
        pytest.skip( "FW exposes no PCL profile" )
    return dev, sensor, profile


@contextmanager
def stream_and_collect( sensor, profile, count ):
    frames = []
    with ExitStack() as cleanup:
        sensor.open( profile )
        cleanup.callback( sensor.close )
        sensor.start( lambda f: frames.append( f ) if len( frames ) < count else None )
        cleanup.callback( sensor.stop )
        deadline = time.monotonic() + TIMEOUT
        while len( frames ) < count and time.monotonic() < deadline:
            time.sleep( 0.05 )
        yield frames


def test_pcl_frames( pcl ):
    dev, sensor, profile = pcl
    vsp = profile.as_video_stream_profile()
    with stream_and_collect( sensor, profile, FRAMES_TO_CHECK ) as frames:
        check.equal( len( frames ), FRAMES_TO_CHECK )
    for f in frames:
        pts = f.as_points()
        check.equal( f.get_profile().stream_type(), rs.stream.point_cloud )
        # every delivered frame is the bare W x H XYZ32F array (invalid frames are dropped)
        check.equal( pts.size(), vsp.width() * vsp.height() )
        check.equal( f.get_data_size(), vsp.width() * vsp.height() * 12 )
        check.is_none( pts.get_texture_coordinates() )


def test_pcl_refused_while_depth_streams( pcl ):
    dev, sensor, _ = pcl
    depth_sensor = dev.first_depth_sensor()
    for pair in PAIRS[config_mode( dev )]['refused']:
        depth_profile, conflicting_profile = depth_and_pcl( dev, sensor, pair )
        depth_frames = []
        depth_sensor.open( depth_profile )
        depth_sensor.start( lambda f: depth_frames.append( 1 ) )
        try:
            # Confirm Depth is delivering frames before testing point-cloud rejection.
            deadline = time.monotonic() + TIMEOUT
            while not depth_frames and time.monotonic() < deadline:
                time.sleep( 0.05 )
            assert depth_frames, "Depth produced no frames before trying to start point cloud"
            # The firmware rejection can be reported by either open() or start().
            with pytest.raises( RuntimeError ):
                sensor.open( conflicting_profile )
                sensor.start( lambda f: None )
        finally:
            for close in ( sensor.stop, sensor.close, depth_sensor.stop, depth_sensor.close ):
                try:
                    close()
                except RuntimeError:
                    pass


def test_pcl_allowed_while_depth_streams( pcl ):
    dev, sensor, _ = pcl
    require_min_fw_version( dev, rsutils.version( "7.62.47733.19084" ), "Depth-first point cloud" )
    depth_sensor = dev.first_depth_sensor()
    depth, matching_profile = depth_and_pcl( dev, sensor, PAIRS[config_mode( dev )]['admitted'] )

    depth_frames = rs.frame_queue( 1 )
    with ExitStack() as cleanup:
        depth_sensor.open( depth )
        cleanup.callback( depth_sensor.close )
        depth_sensor.start( depth_frames )
        cleanup.callback( depth_sensor.stop )
        arrived, _ = depth_frames.try_wait_for_frame( TIMEOUT * 1000 )
        assert arrived, "Depth produced no frames before trying to start point cloud"
        with stream_and_collect( sensor, matching_profile, FRAMES_TO_CHECK ) as frames:
            assert len( frames ) == FRAMES_TO_CHECK, "Point cloud did not deliver enough frames with Depth streaming"
            # Discard the queued Depth frame before checking concurrent delivery.
            depth_frames.poll_for_frame()
            arrived, _ = depth_frames.try_wait_for_frame( TIMEOUT * 1000 )
            assert arrived, "Depth stopped delivering frames while point cloud was streaming"


def test_depth_allowed_while_pcl_streams( pcl ):
    dev, sensor, profile = pcl
    depth_sensor = dev.first_depth_sensor()
    # Depth joins at the PCL source tuple; GMSL FW refuses another resolution or rate
    vsp = profile.as_video_stream_profile()
    depth_profile = next( ( p for p in depth_sensor.profiles
                          if p.stream_type() == rs.stream.depth and p.format() == rs.format.z16 and p.fps() == vsp.fps()
                          and p.as_video_stream_profile().width() == vsp.width()
                          and p.as_video_stream_profile().height() == vsp.height() ), None )
    if not depth_profile:
        pytest.skip( "no Z16 Depth profile at the PCL size and rate" )
    pcl_frames = []
    sensor.open( profile )
    sensor.start( lambda f: pcl_frames.append( 1 ) )
    try:
        depth_sensor.open( depth_profile )
        depth_sensor.start( lambda f: None )
        time.sleep( 1 )
        depth_sensor.stop()
        depth_sensor.close()
    finally:
        sensor.stop()
        sensor.close()
    check.greater( len( pcl_frames ), 0 )


def test_pipeline_depth_and_pcl_refused( pcl ):
    dev, sensor, _ = pcl
    depth_profile, conflicting_profile = depth_and_pcl( dev, sensor, PAIRS[config_mode( dev )]['refused'][0] )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    for p in ( depth_profile, conflicting_profile ):
        cfg.enable_stream( p.stream_type(), p.stream_index(), p.width(), p.height(), p.format(), p.fps() )
    pipe = rs.pipeline()
    # Both profiles must resolve before checking that the firmware refuses the conflict.
    cfg.resolve( rs.pipeline_wrapper( pipe ) )
    try:
        with pytest.raises( RuntimeError ):
            pipe.start( cfg )
    finally:
        try:
            pipe.stop()  # only when the FW let it start, so the next test finds the camera free
        except RuntimeError:
            pass
