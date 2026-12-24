# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import subprocess
import sys

import numpy as np
import pyrealsense2 as rs
import pytest
import sw_device as sw


def _publish( payload ):
    with sw.sensor( "Stereo Module" ) as sensor:
        depth = sensor.video_stream( "Depth", rs.stream.depth, rs.format.z16 )
        sensor.start( depth )
        frame = depth.frame()
        frame.pixels = payload
        return sensor.publish( frame )


def _assert_pixels_equal( data, expected ):
    got = np.frombuffer( bytes( data ), dtype=np.uint16 ).reshape( sw.h, sw.w )
    assert np.array_equal( got, expected ), "non-contiguous pixels changed values"


def test_non_contiguous_pixels_preserve_values():
    pixels = np.arange( sw.w * sw.h, dtype=np.uint16 ).reshape( sw.h, sw.w )
    _assert_pixels_equal( _publish( np.asfortranarray( pixels ) ).get_data(), pixels )


@pytest.mark.parametrize( "view", [ "reversed-columns", "row-stride" ] )
def test_strided_pixels_preserve_values( view ):
    base = np.arange( sw.w * sw.h, dtype=np.uint16 ).reshape( sw.h, sw.w )
    if view == "reversed-columns":
        pixels = base[ :, ::-1 ]
    else:
        pixels = np.arange( sw.w * sw.h * 2, dtype=np.uint16 ).reshape( sw.h * 2, sw.w )[ ::2, : ]
    _assert_pixels_equal( _publish( pixels ).get_data(), np.ascontiguousarray( pixels ) )


@pytest.mark.parametrize( "kind", [ "bytes", "bytearray", "memoryview" ] )
def test_raw_buffer_inputs_preserve_bytes( kind ):
    raw = bytes( ( i * 7 ) % 256 for i in range( sw.w * sw.h * 2 ) )
    payload = { "bytes": raw, "bytearray": bytearray( raw ), "memoryview": memoryview( raw ) }[ kind ]
    assert bytes( _publish( payload ).get_data() ) == raw


def test_pixels_does_not_require_numpy():
    # In a fresh process: pybind11 caches its numpy lookup,
    # so an earlier test here would hide a numpy dependency
    code = (
        "import sys; sys.modules['numpy'] = None; import pyrealsense2 as rs; "
        "rs.software_video_frame().pixels = bytearray( 16 )"
    )
    env = dict( os.environ, PYTHONPATH=os.path.dirname( rs.__file__ ) )
    subprocess.run( [ sys.executable, "-c", code ], env=env, check=True )
