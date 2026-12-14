# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
from perception_helper import device, perception, stereo_profile, depth, start, stop, wait_for, first_frames


pytestmark = [
    pytest.mark.device_each( "D585 Proto Dual RGB" ),
    pytest.mark.device_type( "USB" ),
    pytest.mark.requires( fw="7.62.*.19542" ),
    pytest.mark.context( "nightly" ),
]

PD, PCL = rs.stream.object_detection, rs.stream.point_cloud


@pytest.mark.parametrize( "member,fmt,depth_fps", [
    (PD, rs.format.y8, 30), (PCL, rs.format.xyz32f, 60), (PCL, rs.format.xyzrgb32f, 30)
] )
def test_usb_late_stereo_2c(device, member, fmt, depth_fps):
    """A local Perception owner can switch its private input without losing the output."""
    sensor, profile = perception( device, member, fmt, 640 if member == PCL else None )
    if member == PD:
        profile = next( p for p in sensor.get_stream_profiles() if p.stream_type() == PD and p.fps() == 30 )
        pins = [stereo_profile( device, rs.stream.color, rs.format.nv12, 640, 360, index=i ) for i in ( 1, 2 )]
    else:
        pins = [depth( device, 640, 480, depth_fps )]

    stereo = device.first_depth_sensor()
    output = []
    images = {p.stream_index(): [] for p in pins}
    count = 8 if member == PD else 10
    start( sensor, profile, lambda f: output.append( f.get_frame_number() ) )
    wait_for( output, count )
    start( stereo, pins, lambda f: images[f.get_profile().stream_index()].append( f.get_frame_number() ) )
    for frames in images.values():
        wait_for( frames, 15 )
    wait_for( output, len( output ) + count )
    stop( stereo )
    wait_for( output, len( output ) + count )
    stop( sensor )


@pytest.mark.parametrize( "pd_first", [True, False] )
@pytest.mark.parametrize( "with_depth", [True, False], ids=["depth-ir", "ir-only"] )
def test_usb_2c_detection_rejects_mismatched_depth_and_ir(device, pd_first, with_depth):
    """Reject incompatible stereo pins synchronously and keep the running sensor usable."""
    sensor, _ = perception( device, PD, rs.format.y8 )
    pd = next( p for p in sensor.get_stream_profiles() if p.stream_type() == PD and p.fps() == 30 )
    stereo = device.first_depth_sensor()
    left_size = ( 1280, 720 ) if with_depth else ( 640, 360 )
    pins = [stereo_profile( device, rs.stream.infrared, rs.format.y8, *left_size, index=1 ),
            stereo_profile( device, rs.stream.infrared, rs.format.y8, 1280, 720, index=2 )]
    if with_depth:
        pins.insert( 0, depth( device, 640, 360 ) )
    if not with_depth and not pd_first:
        # Both eyes share one Y8I pin. UVC rejects the first open before OD can join.
        with pytest.raises( RuntimeError, match="same hardware endpoint" ):
            stereo.open( pins )
        pins[1] = stereo_profile( device, rs.stream.infrared, rs.format.y8, *left_size, index=2 )
        images = {1: [], 2: []}
        start( stereo, pins, lambda f: images[f.get_profile().stream_index()].append( f.get_frame_number() ) )
        try:
            for eye in images.values():
                wait_for( eye, 8 )
            first_frames( sensor, pd, 8 )
            for eye in images.values():
                wait_for( eye, len( eye ) + 8 )
        finally:
            stop( stereo )
        return

    first, second = ( sensor, pd ), ( stereo, pins )
    if not pd_first:
        first, second = second, first
    frames = []
    start( *first, lambda f: frames.append( f.get_frame_number() ) )
    try:
        wait_for( frames, 8 )
        with pytest.raises( RuntimeError, match="Depth and infrared must share one resolution" ):
            second[0].open( second[1] )
        wait_for( frames, len( frames ) + 8 )
    finally:
        stop( first[0] )
