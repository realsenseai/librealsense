# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D585 Perception streams: get_camera_active_streams() and the read-back of what runs on the camera.
# FW without GET_PROFILES keeps the old behavior: only the streams the user opened are listed.

import pytest
import pyrealsense2 as rs
from perception_helper import device, perception, depth, start, stop, wait_for, first_frames

pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_type_exclude( "DDS" ),
    pytest.mark.device_exclude( "D585S" ),   # the safety SKU has no perception sensor
    pytest.mark.context( "nightly" ),
]

PD, OCC, DEPTH, COLOR = rs.stream.object_detection, rs.stream.occupancy, rs.stream.depth, rs.stream.color


@pytest.fixture
def readback(device):
    """Skips on FW that cannot report its running streams: Occupancy runs Depth, which only a read-back lists as running."""
    sensor, occ = perception( device, OCC )
    sensor.open( occ )
    try:
        reads_back = DEPTH in running( device.first_depth_sensor() )
    finally:
        sensor.close()
    if not reads_back:
        pytest.skip( "FW has no GET_PROFILES" )


def sensor_with(dev, stream_type):
    for s in dev.query_sensors():
        if not s.is_perception_sensor() and any( p.stream_type() == stream_type for p in s.get_stream_profiles() ):
            return s
    pytest.skip( f"Device has no {stream_type} stream" )


def running(sensor):
    return { p.stream_type() for p in sensor.get_camera_active_streams() }


def test_running_follows_open_and_close(device):
    """The user's own stream is listed once open(p) returns, and not after close(p) returns."""
    sensor, od = perception( device, PD )
    assert PD not in running( sensor )
    sensor.open( od )
    assert PD in running( sensor ), "listed when open(p) returns, before start()"
    sensor.start( lambda f: None )
    sensor.close( [od] )
    assert PD not in running( sensor ), "gone when close(p) returns"


def test_dependency_color_for_object_detection(device, readback):
    """Object Detection makes the camera run Color on its own: it is listed as running on the Color sensor, not the Perception one."""
    sensor, od = perception( device, PD )
    color = sensor_with( device, COLOR )
    assert COLOR not in running( color )
    sensor.open( od )
    try:
        assert COLOR in running( color )
        assert color.get_active_streams() == [], "user-opened only"
        assert COLOR not in running( sensor )
    finally:
        sensor.close()
    assert COLOR not in running( color ), "released with the Object Detection that needed it"


def test_dependency_depth_for_occupancy(device, readback):
    sensor, occ = perception( device, OCC )
    stereo = device.first_depth_sensor()
    sensor.open( occ )
    try:
        assert DEPTH in running( stereo )
        assert stereo.get_active_streams() == []
    finally:
        sensor.close()
    assert DEPTH not in running( stereo )


def test_running_depth_opens_only_at_its_profile(device, readback):
    """While Occupancy runs Depth, another Depth profile is refused and the running one opens."""
    sensor, occ = perception( device, OCC )
    stereo = device.first_depth_sensor()
    sensor.open( occ )
    try:
        current = next( p for p in stereo.get_camera_active_streams() if p.stream_type() == DEPTH ).as_video_stream_profile()
        other = next( p for p in stereo.get_stream_profiles() if p.stream_type() == DEPTH and p.fps() == current.fps()
                      and ( p.as_video_stream_profile().width(), p.as_video_stream_profile().height() ) != ( current.width(), current.height() ) )
        with pytest.raises( RuntimeError, match="already runs at" ):
            stereo.open( other )
        first_frames( stereo, depth( device, current.width(), current.height(), current.fps() ), 10 )
    finally:
        sensor.close()


def test_open_dependency_first_at_another_profile(device, readback):
    """Depth is open at 640x480 first. The camera runs Occupancy on it, and Depth keeps streaming."""
    sensor, occ = perception( device, OCC )
    stereo = device.first_depth_sensor()
    got = []
    start( stereo, depth( device, 640, 480 ), lambda f: got.append( f.get_frame_number() ) )
    try:
        wait_for( got, 1 )
        sensor.open( occ )
        try:
            current = next( p.as_video_stream_profile() for p in stereo.get_camera_active_streams() if p.stream_type() == DEPTH )
            assert ( current.width(), current.height() ) == ( 640, 480 ), "the camera runs Occupancy on the user's Depth"
            assert OCC in running( sensor )
        finally:
            sensor.close()
        wait_for( got, len( got ) + 1 )   # Depth keeps delivering
    finally:
        stop( stereo )
