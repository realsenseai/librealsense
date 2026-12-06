# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import numpy as np
import pyrealsense2 as rs
import sw_device as sw


def test_non_contiguous_pixels_preserve_values():
    with sw.sensor( "Stereo Module" ) as sensor:
        depth = sensor.video_stream( "Depth", rs.stream.depth, rs.format.z16 )
        sensor.start( depth )

        pixels = np.arange( sw.w * sw.h, dtype=np.uint16 ).reshape( sw.h, sw.w )
        view = np.asfortranarray( pixels )  # same shape, not C-contiguous

        frame = depth.frame()
        frame.pixels = view
        received = sensor.publish( frame )

        got = np.frombuffer( bytes( received.get_data() ), dtype=np.uint16 ).reshape( sw.h, sw.w )
        assert np.array_equal( got, pixels ), "non-contiguous pixels changed values"
