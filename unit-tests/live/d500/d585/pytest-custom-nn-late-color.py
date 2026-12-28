# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Color started while Custom NN streams: the camera serves only the profiles its running graph can (1280x720 @ 30),
# refuses others at STREAMON, and the SDK says so instead of the raw driver error. Needs a model in slot 2.

import pytest
import pyrealsense2 as rs
from perception_helper import device, perception, stereo_profile, start, wait_for

pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),
    pytest.mark.requires( fw="7.62.47649" ),  # first FW that refuses a late Color instead of starting it with no frames
]


@pytest.mark.device_exclude( "Dual RGB" )   # no single Color sensor in dual RGB
def test_late_color_refused_then_joins( device ):
    nn_sensor, nn_profile = perception( device, rs.stream.custom_nn, fps=30 )   # skips when slot 2 holds no model
    color = device.first_color_sensor()
    nn_frames, color_frames = [], []
    start( nn_sensor, nn_profile, lambda f: nn_frames.append( f.get_frame_number() ) )
    wait_for( nn_frames, 1 )
    with pytest.raises( RuntimeError, match="can't add Color 640x480 RGB8 @ 30 Hz to the running Custom NN stream; "
                                            "start Color before Custom NN" ):
        color.open( stereo_profile( device, rs.stream.color, rs.format.rgb8, 640, 480, sensor=color ) )
    # Custom NN keeps running, and a profile the running graph serves joins without a reset
    start( color, stereo_profile( device, rs.stream.color, rs.format.yuyv, 1280, 720, sensor=color ),
           lambda f: color_frames.append( f.get_frame_number() ) )
    wait_for( color_frames, 1 )
    wait_for( nn_frames, len( nn_frames ) + 1 )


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
