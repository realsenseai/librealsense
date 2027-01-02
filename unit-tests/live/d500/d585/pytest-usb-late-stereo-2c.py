# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
from perception_helper import device, perception, stereo_profile, depth, start, stop, wait_for, first_frames


pytestmark = [
    pytest.mark.device_each( "D585 Proto Dual RGB" ),
    pytest.mark.device_type( "USB" ),
    pytest.mark.context( "nightly" ),
]

PD, PCL = rs.stream.object_detection, rs.stream.point_cloud


def start_stereo(stereo, pins):
    images = {p.stream_index(): [] for p in pins}
    start( stereo, pins, lambda f: images[f.get_profile().stream_index()].append( f.get_frame_number() ) )
    return images.values()


@pytest.mark.known_issue( "RSDEV-17549", fw_below="7.63.58822",
    reason="FW may fail to start Stereo or deliver frames when Perception is already streaming" )
@pytest.mark.parametrize( "member,fmt,depth_fps", [
    (PD, rs.format.y8, 30), (PCL, rs.format.xyz32f, 60), (PCL, rs.format.xyzrgb32f, 30)
] )
def test_usb_late_stereo_2c(device, member, fmt, depth_fps):
    """A local Perception owner can switch its private input without losing the output."""
    if member == PD:
        sensor, profile = perception( device, member, fmt, fps=30 )
        pins = [stereo_profile( device, rs.stream.color, rs.format.nv12, 640, 360, index=i ) for i in ( 1, 2 )]
    else:
        sensor, profile = perception( device, member, fmt, 640 )
        pins = [depth( device, 640, 480, depth_fps )]

    stereo = device.first_depth_sensor()
    output = []
    count = 8 if member == PD else 10
    start( sensor, profile, lambda f: output.append( f.get_frame_number() ) )
    wait_for( output, count )
    for frames in start_stereo( stereo, pins ):
        wait_for( frames, 15 )
    wait_for( output, len( output ) + count )
    stop( stereo )
    wait_for( output, len( output ) + count )
    stop( sensor )


def test_usb_2c_ir_endpoint_recovery(device):
    """The shared Y8I endpoint requires matching eyes and remains usable after refusal."""
    sensor, pd = perception( device, PD, rs.format.y8, fps=30 )
    stereo = device.first_depth_sensor()
    pins = [stereo_profile( device, rs.stream.infrared, rs.format.y8, 640, 360, index=1 ),
            stereo_profile( device, rs.stream.infrared, rs.format.y8, 1280, 720, index=2 )]
    with pytest.raises( RuntimeError, match="same hardware endpoint" ):
        stereo.open( pins )
    pins[1] = stereo_profile( device, rs.stream.infrared, rs.format.y8, 640, 360, index=2 )
    images = start_stereo( stereo, pins )
    for eye in images:
        wait_for( eye, 8 )
    first_frames( sensor, pd, 8 )
    for eye in images:
        wait_for( eye, len( eye ) + 8 )
