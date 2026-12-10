# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Dual RGB rectification has no FW read command. Building a device object (each query_devices()) used to write
# the default (off) to the FW, so a value set on another object was lost before it streamed. The option's value
# is now written on open, never on construction.
#
# Rectification is judged from the image, since the option cannot be read back: the rectified color 1 image is
# scaled relative to the raw one. Needs a static, textured scene.

import pytest
import numpy as np
import cv2
import pyrealsense2 as rs


pytestmark = [
    pytest.mark.device_each( "Dual RGB" ),
    pytest.mark.context( "nightly" ),
    pytest.mark.requires( option=rs.option.dual_rgb_rectification ),
]

OPT = rs.option.dual_rgb_rectification
WIDTH, HEIGHT = 640, 480     # rectification with depth: widths that are a multiple of 64
MIN_SCALE_CHANGE = 0.005     # rectified vs raw: ~1.5%; raw vs raw: < 0.1%


@pytest.fixture
def device( test_device ):
    dev, ctx = test_device
    yield dev, ctx
    dev.first_depth_sensor().set_option( OPT, 0 )


def color1( dev, ctx, value, between=lambda: None ):
    """Median color 1 image streamed on `dev` after setting `value` on it, then calling `between`"""
    dev.first_depth_sensor().set_option( OPT, value )
    between()
    cfg = rs.config()
    cfg.enable_stream( rs.stream.depth, WIDTH, HEIGHT, rs.format.z16, 30 )
    cfg.enable_stream( rs.stream.color, 1, WIDTH, HEIGHT, rs.format.rgb8, 30 )
    pipe = rs.pipeline( ctx )
    pipe.set_device( dev )
    pipe.start( cfg )
    try:
        images = []
        for i in range( 40 ):
            frame = pipe.wait_for_frames().first( rs.stream.color )
            if i >= 20:
                images.append( cv2.cvtColor( np.asanyarray( frame.get_data() ), cv2.COLOR_RGB2GRAY ) )
    finally:
        pipe.stop()
    return np.median( images, 0 ).astype( np.uint8 )


def scale( reference, image ):
    """Scale of `image` relative to `reference`"""
    points = cv2.goodFeaturesToTrack( reference, 500, 0.01, 8 )
    assert points is not None and len( points ) > 50, "scene has too little texture"
    moved, ok, _ = cv2.calcOpticalFlowPyrLK( reference, image, points, None, winSize=( 21, 21 ), maxLevel=3 )
    ok = ok[:, 0] == 1
    m, _ = cv2.estimateAffinePartial2D( points[ok, 0], moved[ok, 0], ransacReprojThreshold=1.0 )
    return float( np.hypot( m[0, 0], m[1, 0] ) )


def test_new_device_object_does_not_reset( device ):
    dev, ctx = device
    raw = color1( dev, ctx, 0 )
    assert abs( scale( raw, color1( dev, ctx, 0 ) ) - 1 ) < MIN_SCALE_CHANGE / 2       # the measure is stable
    assert abs( scale( raw, color1( dev, ctx, 1 ) ) - 1 ) > MIN_SCALE_CHANGE           # rectified
    # A device object built between setting and streaming must not turn rectification off
    rectified = color1( dev, ctx, 1, between=lambda: ctx.query_devices()[0].get_info( rs.camera_info.name ) )
    assert abs( scale( raw, rectified ) - 1 ) > MIN_SCALE_CHANGE
