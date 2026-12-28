# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Dual RGB rectification is kept by the FW and read back from it, so building another device object of the camera
# must not reset it, and it can only change while depth is stopped.

import pytest
import pyrealsense2 as rs
from profiles_helper import profile


pytestmark = [
    pytest.mark.device_each( "Dual RGB" ),   # D585 in dual RGB, and D535 Passive Dual RGB by name
    pytest.mark.requires( option=rs.option.dual_rgb_rectification ),
]

OPT = rs.option.dual_rgb_rectification


@pytest.fixture
def sensor( test_device ):
    dev, ctx = test_device
    sensor = dev.first_depth_sensor()
    original = sensor.get_option( OPT )
    yield sensor, dev, ctx
    sensor.set_option( OPT, original )


def test_new_device_object_keeps_value( sensor ):
    sensor, dev, ctx = sensor
    serial = dev.get_info( rs.camera_info.serial_number )
    for value in ( 1, 0 ):
        sensor.set_option( OPT, value )
        other = next( d for d in ctx.query_devices() if d.get_info( rs.camera_info.serial_number ) == serial )
        assert other.first_depth_sensor().get_option( OPT ) == value
        assert sensor.get_option( OPT ) == value


def test_read_only_while_streaming( sensor ):
    sensor, _, _ = sensor
    sensor.set_option( OPT, 1 )
    sensor.open( profile( sensor, rs.stream.depth, 0, rs.format.z16 ) )
    frames = rs.frame_queue()
    sensor.start( frames )
    try:
        frames.wait_for_frame()
        assert sensor.is_option_read_only( OPT )   # the Viewer greys it out
        with pytest.raises( RuntimeError, match="cannot be changed while streaming" ):
            sensor.set_option( OPT, 0 )
        assert sensor.get_option( OPT ) == 1
    finally:
        sensor.stop()
        sensor.close()
    assert not sensor.is_option_read_only( OPT )
