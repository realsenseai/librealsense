# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D585 segmentation over USB: the Mode and Class options, and the RGB mask stream (RS2_STREAM_SEGMENTATION,
# index RGB_MASK). The mask profiles show only on FW whose STREAM_SELECT reaches 4: the USB mask test build
# 7.63.59102.19930 does, default FW builds don't yet, so the stream tests skip on those. The mask content depends
# on the scene: only its values are checked.

import pytest
import time
import numpy as np
import pyrealsense2 as rs
from pytest_check import check
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),    # no segmentation on D585S
    pytest.mark.device_type_exclude( "GMSL" ),  # no mask member over GMSL yet
    pytest.mark.requires( option=rs.option.segmentation_class ),
]

TIMEOUT = 10        # [sec]
STREAM_TIME = 3     # [sec]
MASK_LABELS = { int( rs.segmentation_label.none ), int( rs.segmentation_label.floor ) }   # floor only, for now


def perception( dev ):
    return next( s for s in dev.query_sensors() if s.supports( rs.option.segmentation_class ) )


def mask_profiles( sensor ):
    return [p for p in sensor.profiles if p.stream_type() == rs.stream.segmentation]


def mask_profile( sensor, fps ):
    for p in mask_profiles( sensor ):
        if p.fps() == fps and p.stream_index() == int( rs.segmentation_output.rgb_mask ):
            return p
    pytest.skip( f"FW offers no {fps} fps RGB mask (STREAM_SELECT < 4)" )


@pytest.fixture
def sensor( test_device ):
    dev, _ = test_device
    s = perception( dev )
    mode, classes = s.get_option( rs.option.segmentation_mode ), s.get_option( rs.option.segmentation_class )
    yield s
    s.set_option( rs.option.segmentation_mode, mode )
    s.set_option( rs.option.segmentation_class, classes )


def test_class_option( sensor ):
    r = sensor.get_option_range( rs.option.segmentation_class )
    assert r.min == 1
    assert int( r.max ) & rs.segmentation_class.floor, "floor is not a supported class"
    sensor.set_option( rs.option.segmentation_class, rs.segmentation_class.floor )
    assert sensor.get_option( rs.option.segmentation_class ) == rs.segmentation_class.floor
    with pytest.raises( RuntimeError ):
        sensor.set_option( rs.option.segmentation_class, 0 )
    unsupported = ~int( r.max ) & 0xFF
    if unsupported:
        with pytest.raises( RuntimeError ):
            sensor.set_option( rs.option.segmentation_class, unsupported & -unsupported )


def test_mode_option( sensor ):
    r = sensor.get_option_range( rs.option.segmentation_mode )
    assert r.min <= int( rs.segmentation_mode.high_speed ) <= r.max
    sensor.set_option( rs.option.segmentation_mode, rs.segmentation_mode.high_speed )
    assert sensor.get_option( rs.option.segmentation_mode ) == rs.segmentation_mode.high_speed
    assert sensor.get_option_value_description( rs.option.segmentation_mode, rs.segmentation_mode.high_speed ) == "High Speed"


@pytest.mark.parametrize( "fps", [30, 15] )
def test_rgb_mask_streams( sensor, fps ):
    profile = mask_profile( sensor, fps )
    vsp = profile.as_video_stream_profile()
    assert ( vsp.width(), vsp.height(), profile.format() ) == ( 640, 360, rs.format.y8 )
    sensor.set_option( rs.option.segmentation_mode, rs.segmentation_mode.high_speed )
    sensor.set_option( rs.option.segmentation_class, rs.segmentation_class.floor )

    frames, errors = [], []

    def on_frame( f ):
        try:
            labels = set( np.unique( np.asanyarray( f.get_data() ) ).tolist() )
            md = { m: f.get_frame_metadata( m ) if f.supports_frame_metadata( m ) else None
                   for m in ( rs.frame_metadata_value.segmentation_mode, rs.frame_metadata_value.segmentation_classes,
                              rs.frame_metadata_value.color_frame_counter ) }
            frames.append( ( f.get_profile().stream_type(), f.get_profile().stream_index(), f.get_data_size(), labels, md ) )
        except Exception as e:
            errors.append( str( e ) )

    sensor.open( profile )
    try:
        sensor.start( on_frame )
        try:
            deadline = time.time() + TIMEOUT
            while not frames and time.time() < deadline:
                time.sleep( 0.05 )
            first = len( frames )
            time.sleep( STREAM_TIME )
            count = len( frames ) - first
            with pytest.raises( RuntimeError ):  # options are locked while a Mapping stream is open
                sensor.set_option( rs.option.segmentation_class, rs.segmentation_class.floor )
        finally:
            sensor.stop()
    finally:
        sensor.close()

    check.equal( errors, [], "reading a mask frame threw" )
    assert frames, f"no mask frame within {TIMEOUT}s"
    check.greater( count, fps * STREAM_TIME * 0.8, f"{count} frames in {STREAM_TIME}s at {fps} fps" )
    for i, ( stream, index, size, labels, md ) in enumerate( frames ):
        check.equal( ( stream, index ), ( rs.stream.segmentation, int( rs.segmentation_output.rgb_mask ) ), f"frame {i}" )
        check.equal( size, 640 * 360, f"frame {i} size" )
        check.is_true( labels <= MASK_LABELS, f"frame {i}: labels {labels}" )
        check.equal( md[rs.frame_metadata_value.segmentation_mode], int( rs.segmentation_mode.high_speed ), f"frame {i} mode" )
        check.equal( md[rs.frame_metadata_value.segmentation_classes], int( rs.segmentation_class.floor ), f"frame {i} classes" )
        check.is_not_none( md[rs.frame_metadata_value.color_frame_counter], f"frame {i} color frame counter" )
    log.info( f"{count} mask frames in {STREAM_TIME}s at {fps} fps" )


def test_rgb_mask_is_alone_on_ep12( sensor ):
    profile = mask_profile( sensor, 30 )
    others = [p for p in sensor.profiles if p.stream_type() in
              ( rs.stream.occupancy, rs.stream.labeled_point_cloud, rs.stream.point_cloud )]
    assert others, "no other Mapping stream to combine with"
    for other in others[:1] + others[-1:]:
        with pytest.raises( RuntimeError, match="Segmentation" ):
            sensor.open( [profile, other] )
