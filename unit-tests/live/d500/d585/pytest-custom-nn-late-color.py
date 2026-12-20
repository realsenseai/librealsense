# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Color started while Custom NN streams: the camera serves only the profiles its running graph can (1280x720 @ 30),
# refuses others at STREAMON, and the SDK says so instead of the raw driver error. Needs a model in slot 2.

import pytest
import pyrealsense2 as rs
from perception_helper import perception, stereo_profile

pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),
    pytest.mark.requires( fw="7.62.47649" ),  # first FW that refuses a late Color instead of starting it with no frames
]


@pytest.mark.device_exclude( "Dual RGB" )   # no single Color sensor in dual RGB
def test_late_color_refused_then_joins( test_device ):
    dev, _ = test_device
    nn_sensor, _ = perception( dev, rs.stream.custom_nn )   # skips when slot 2 holds no model
    color = dev.first_color_sensor()
    nn_queue, color_queue = rs.frame_queue( 10 ), rs.frame_queue( 10 )

    nn_sensor.open( next( p for p in nn_sensor.get_stream_profiles()
                          if p.stream_type() == rs.stream.custom_nn and p.fps() == 30 ) )
    nn_sensor.start( nn_queue )
    try:
        nn_queue.wait_for_frame( 5000 )
        with pytest.raises( RuntimeError, match="can't add Color 640x480 RGB8 @ 30 Hz to the running Custom NN stream; "
                                                "start Color before Custom NN" ):
            color.open( stereo_profile( dev, rs.stream.color, rs.format.rgb8, 640, 480, sensor=color ) )
        # Custom NN keeps running, and a profile the running graph serves joins without a reset
        color.open( stereo_profile( dev, rs.stream.color, rs.format.yuyv, 1280, 720, sensor=color ) )
        color.start( color_queue )
        color_queue.wait_for_frame( 5000 )
        nn_queue.wait_for_frame( 5000 )
        color.stop()
        color.close()
    finally:
        nn_sensor.stop()
        nn_sensor.close()


def test_pipeline_starts_color_first( test_device ):
    # The pipeline opens Color before Custom NN, so a profile refused as a late Color works here
    dev, ctx = test_device
    perception( dev, rs.stream.custom_nn )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.custom_nn, rs.format.y8, 30 )
    cfg.enable_stream( rs.stream.color, 640, 480, rs.format.rgb8, 30 )
    pipe = rs.pipeline( ctx )
    pipe.start( cfg )
    try:
        streams = set()
        for _ in range( 60 ):
            streams |= { f.get_profile().stream_type() for f in pipe.wait_for_frames() }
        assert streams == { rs.stream.custom_nn, rs.stream.color }
    finally:
        pipe.stop()
