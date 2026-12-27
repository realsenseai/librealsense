# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import logging
import struct
import pyrealsense2 as rs
from pytest_check import check
import sw_device as sw

log = logging.getLogger(__name__)


def test_option_range_order():
    r = rs.option_range( 0, 100, 5, 20 )
    check.equal( r.min, 0 )
    check.equal( r.max, 100 )
    check.equal( r.step, 5 )
    check.equal( r.default, 20 )


def test_depth_units():
    with sw.sensor( "Stereo Module" ) as sensor:
        depth = sensor.video_stream( "Depth", rs.stream.depth, rs.format.z16 )
        sensor.start( depth )

        log.debug( "By default, frames do not have units" )
        f = depth.frame()
        check.equal( f.depth_units, 0. )

        # Publish it
        f = sensor.publish( f )

        log.debug( "rs.stream.depth should generate depth-frames" )
        df = rs.depth_frame( f )
        assert df  # hard-abort: legacy used on_fail=test.ABORT here

        log.debug( "No DEPTH_UNITS; Units should be 0" )
        check.is_false( sensor.supports( rs.option.depth_units ) )
        check.equal( df.get_units(), 0. )
        check.equal( df.get_distance( 0, 0 ), 0. )

        log.debug( "Set the sensor DEPTH_UNITS" )
        sensor.add_option( rs.option.depth_units, rs.option_range( 0, 1, 0.001, 0.001 ), True )
        #check.equal( sensor.get_option( rs.option.depth_units ), 0.001 )   it's not set yet
        sensor.set_option( rs.option.depth_units, 0.001 )

        log.debug( "Frame units should not change after the fact" )
        sensor.set_option( rs.option.depth_units, 0.001 )
        check.equal( df.get_units(), 0. )
        check.equal( df.get_distance( 0, 0 ), 0. )

        log.debug( "But if we generate a new frame..." )
        f = depth.frame()
        check.equal( f.depth_units, 0. )

        # Publish it
        f = sensor.publish( f )
        df = rs.depth_frame( f )

        log.debug( "New frame should pick up DEPTH_UNITS" )
        check.almost_equal( df.get_units(), 0.001, abs=0.00000001 )
        # sw.py uses 0x69 to fill the buffer, and Z16 is 16-bit so the pixel value should be 0x6969
        # and the units are 0.001, so distance (pixel*units) should be 26.985:
        check.almost_equal( df.get_distance( 0, 0 ), 26.985, abs=0.000001 )


def test_depth_distance_with_row_padding():
    with sw.sensor( "Stereo Module" ) as sensor:
        depth = sensor.video_stream( "Depth", rs.stream.depth, rs.format.z16 )
        sensor.start( depth )

        packed_stride = sw.w * 2
        for stride in ( 0, packed_stride, packed_stride + 1, packed_stride + 16 ):
            f = depth.frame()
            f.stride = stride
            f.depth_units = 0.001
            row_bytes = stride or packed_stride
            pixels = bytearray( row_bytes * sw.h )
            struct.pack_into( "=H", pixels, row_bytes + f.bpp, 1500 )
            f.pixels = pixels

            df = rs.depth_frame( sensor.publish( f ) )
            check.equal( df.get_stride_in_bytes(), row_bytes )
            check.almost_equal( df.get_distance( 1, 1 ), 1.5, abs=0.000001 )


def test_default_video_stride():
    for stream_type, fmt, bpp, expected in (
        ( rs.stream.color, rs.format.rgb8, 3, sw.w * 3 ),
        ( rs.stream.infrared, rs.format.y8, 1, sw.w ),
        ( rs.stream.color, rs.format.mjpeg, 1, 0 ),
        ( rs.stream.color, rs.format.h264, 1, 0 ),
        ( rs.stream.depth, rs.format.z16h, 2, 0 ),
    ):
        with sw.sensor( "Software" ) as sensor:
            stream = sensor.video_stream( "Video", stream_type, fmt, bpp )
            sensor.start( stream )
            f = stream.frame()
            f.stride = 0
            video = sensor.publish( f ).as_video_frame()
            check.equal( video.get_stride_in_bytes(), expected, str( fmt ) )


def test_disparity_distance():
    with sw.sensor( "Stereo Module" ) as sensor:
        depth = sensor.video_stream( "Depth", rs.stream.depth, rs.format.z16 )
        i = rs.intrinsics()
        i.width, i.height, i.ppx, i.ppy, i.fx, i.fy = sw.w, sw.h, sw.w / 2, sw.h / 2, 600, 300
        depth._handle.intrinsics = i
        sensor.add_option( rs.option.depth_units, rs.option_range( 0, 1, 0.001, 0.001 ), True )
        sensor.add_option( rs.option.stereo_baseline, rs.option_range( 0, 100, 1, 50 ), True )
        sensor.set_option( rs.option.stereo_baseline, 50 )
        sensor.start( depth )

        f = depth.frame()
        pixels = bytearray( depth._pixels )
        struct.pack_into( "=H", pixels, ( sw.w + 1 ) * 2, 1500 )
        struct.pack_into( "=H", pixels, ( sw.w * 2 + 2 ) * 2, 0 )  # a hole
        f.pixels = pixels
        df = rs.depth_frame( sensor.publish( f ) )

        disparity = rs.disparity_transform( True ).process( df ).as_depth_frame()
        check.equal( disparity.get_profile().format(), rs.format.disparity32 )
        for x, y in ( ( 0, 0 ), ( 1, 1 ), ( 2, 2 ) ):
            check.almost_equal( disparity.get_distance( x, y ), df.get_distance( x, y ), rel=0.0001 )
