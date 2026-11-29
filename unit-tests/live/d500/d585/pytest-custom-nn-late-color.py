# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Color started while Custom NN streams: the camera serves only the profiles its running graph can (1280x720 @ 30),
# refuses others at STREAMON, and the SDK says so instead of the raw driver error. Needs a model in slot 2.

import pytest
import pyrealsense2 as rs

pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),
    pytest.mark.requires( fw="7.62.47649" ),  # first FW that refuses a late Color instead of starting it with no frames
]


def profile( sensor, stream, width, height, fmt, fps ):
    for p in sensor.get_stream_profiles():
        if p.stream_type() == stream and p.format() == fmt and p.fps() == fps:
            vp = p.as_video_stream_profile()
            if ( vp.width(), vp.height() ) == ( width, height ):
                return p
    pytest.skip( f"no {stream} {width}x{height} {fmt} @ {fps} profile" )


def test_late_color_refused_then_joins( test_device ):
    dev, _ = test_device
    perception = next( ( s for s in dev.query_sensors()
                         if any( p.stream_type() == rs.stream.custom_nn for p in s.get_stream_profiles() ) ), None )
    if not perception:
        pytest.skip( "no Custom NN profile: slot 2 holds no model" )
    color = dev.first_color_sensor()
    nn_queue, color_queue = rs.frame_queue( 10 ), rs.frame_queue( 10 )

    perception.open( next( p for p in perception.get_stream_profiles()
                           if p.stream_type() == rs.stream.custom_nn and p.fps() == 30 ) )
    perception.start( nn_queue )
    try:
        nn_queue.wait_for_frame( 5000 )
        with pytest.raises( RuntimeError, match="can't add Color 640x480 RGB8 @ 30 to the running Custom NN stream" ):
            color.open( profile( color, rs.stream.color, 640, 480, rs.format.rgb8, 30 ) )
        # Custom NN keeps running, and a profile the running graph serves joins without a reset
        color.open( profile( color, rs.stream.color, 1280, 720, rs.format.yuyv, 30 ) )
        color.start( color_queue )
        color_queue.wait_for_frame( 5000 )
        nn_queue.wait_for_frame( 5000 )
        color.stop()
        color.close()
    finally:
        perception.stop()
        perception.close()
