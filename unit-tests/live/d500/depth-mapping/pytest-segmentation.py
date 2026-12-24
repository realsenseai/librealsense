# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D585 segmentation over USB and GMSL: the Mode and Class options, and the RGB mask stream (RS2_STREAM_SEGMENTATION,
# index RGB_MASK). The mask profiles show only on FW that offers the mask: over USB its STREAM_SELECT reaches 4 (the
# test build 7.63.59102.19930 does), over GMSL its IR node has the mask's RSVL record. The stream tests skip on other
# FW. The mask content depends on the scene: only its values are checked.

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
    pytest.mark.requires( option=rs.option.segmentation_class ),
]

TIMEOUT = 10        # [sec]
STREAM_TIME = 3     # [sec]
FLOOR = 1 << int( rs.segmentation_class.floor )             # as the Class option and the metadata hold it
MASK_LABELS = { 0, int( rs.segmentation_class.floor ) + 1 }  # no class, floor


def perception( dev ):
    return next( s for s in dev.query_sensors() if s.supports( rs.option.segmentation_class ) )


def mask_profiles( sensor ):
    return [p for p in sensor.profiles if p.stream_type() == rs.stream.segmentation]


def mask_profile( sensor, fps ):
    for p in mask_profiles( sensor ):
        if p.fps() == fps and p.stream_index() == int( rs.segmentation_output.rgb_mask ):
            return p
    pytest.skip( f"FW offers no {fps} fps RGB mask" )


def select_floor( sensor ):
    sensor.set_option( rs.option.segmentation_mode, rs.segmentation_mode.high_speed )
    sensor.set_option( rs.option.segmentation_class, FLOOR )


def wait_for( condition ):
    deadline = time.time() + TIMEOUT
    while not condition():
        if time.time() >= deadline:
            return False
        time.sleep( 0.05 )
    return True


def find_color_sensor( dev ):
    """:return: the dedicated color sensor, or None in dual RGB, where Color belongs to the depth sensor"""
    return next( ( s for s in dev.query_sensors() if s.is_color_sensor() ), None )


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
    assert int( r.max ) & FLOOR, "floor is not a supported class"
    sensor.set_option( rs.option.segmentation_class, FLOOR )
    assert sensor.get_option( rs.option.segmentation_class ) == FLOOR
    with pytest.raises( RuntimeError ):
        sensor.set_option( rs.option.segmentation_class, 0 )
    unsupported = ~int( r.max ) & 0xFF
    if unsupported:
        with pytest.raises( RuntimeError ):
            sensor.set_option( rs.option.segmentation_class, unsupported & -unsupported )


def test_mode_option( sensor ):
    r = sensor.get_option_range( rs.option.segmentation_mode )
    assert r.min == int( rs.segmentation_mode.high_speed ) <= r.max
    sensor.set_option( rs.option.segmentation_mode, rs.segmentation_mode.high_speed )
    assert sensor.get_option( rs.option.segmentation_mode ) == rs.segmentation_mode.high_speed
    assert sensor.get_option_value_description( rs.option.segmentation_mode, rs.segmentation_mode.high_speed ) == "High Speed"


@pytest.mark.parametrize( "fps", [30, 15] )
def test_rgb_mask_streams( sensor, fps ):
    profile = mask_profile( sensor, fps )
    vsp = profile.as_video_stream_profile()
    assert ( vsp.width(), vsp.height(), profile.format() ) == ( 640, 360, rs.format.y8 )
    select_floor( sensor )

    frames, errors = [], []

    def on_frame( f ):
        try:
            labels = set( np.unique( np.asanyarray( f.get_data() ) ).tolist() )
            md = { m: f.get_frame_metadata( m ) if f.supports_frame_metadata( m ) else None
                   for m in ( rs.frame_metadata_value.segmentation_mode, rs.frame_metadata_value.segmentation_classes,
                              rs.frame_metadata_value.color_frame_counter ) }
            shape = ( f.as_video_frame().get_width(), f.as_video_frame().get_height() ) if f.is_video_frame() else None
            frames.append( ( f.get_profile().stream_type(), f.get_profile().stream_index(), shape, f.get_data_size(), labels, md ) )
        except Exception as e:
            errors.append( str( e ) )

    sensor.open( profile )
    try:
        sensor.start( on_frame )
        try:
            wait_for( lambda: frames )
            first = len( frames )
            time.sleep( STREAM_TIME )
            count = len( frames ) - first
            with pytest.raises( RuntimeError ):  # options are locked while a Mapping stream is open
                sensor.set_option( rs.option.segmentation_class, FLOOR )
        finally:
            sensor.stop()
    finally:
        sensor.close()

    check.equal( errors, [], "reading a mask frame threw" )
    assert frames, f"no mask frame within {TIMEOUT}s"
    check.greater( count, fps * STREAM_TIME * 0.8, f"{count} frames in {STREAM_TIME}s at {fps} fps" )
    for i, ( stream, index, shape, size, labels, md ) in enumerate( frames ):
        check.equal( ( stream, index ), ( rs.stream.segmentation, int( rs.segmentation_output.rgb_mask ) ), f"frame {i}" )
        check.equal( shape, ( 640, 360 ), f"frame {i} is not a 640x360 video frame" )
        check.equal( size, 640 * 360, f"frame {i} size" )
        check.is_true( labels <= MASK_LABELS, f"frame {i}: labels {labels}" )
        check.equal( md[rs.frame_metadata_value.segmentation_mode], int( rs.segmentation_mode.high_speed ), f"frame {i} mode" )
        check.equal( md[rs.frame_metadata_value.segmentation_classes], FLOOR, f"frame {i} classes" )
        check.is_not_none( md[rs.frame_metadata_value.color_frame_counter], f"frame {i} color frame counter" )
    log.info( f"{count} mask frames in {STREAM_TIME}s at {fps} fps" )


@pytest.mark.known_issue( "RSDEV-18145", device="Dual RGB", device_type="GMSL",
    reason="the FW refuses the mask while Color streams" )
def test_rgb_mask_with_color( test_device, sensor ):
    """The mask beside the color image it is built from. Color streams first: in dual RGB over USB the FW refuses
    Color after the mask, and sends no mask frame when the mask opens before the first color frame"""
    mask = mask_profile( sensor, 30 )
    dev, _ = test_device
    color_sensor = find_color_sensor( dev ) or dev.first_depth_sensor()
    color = next( p for p in color_sensor.profiles
                  if p.stream_type() == rs.stream.color and p.stream_index() in ( 0, 1 )
                  and p.format() == rs.format.rgb8 and p.fps() == 30
                  and ( p.as_video_stream_profile().width(), p.as_video_stream_profile().height() ) == ( 640, 360 ) )
    select_floor( sensor )

    counts = { rs.stream.color: 0, rs.stream.segmentation: 0 }

    def on_frame( f ):
        counts[f.get_profile().stream_type()] += 1

    started = []
    try:
        for s, profile in ( ( color_sensor, color ), ( sensor, mask ) ):
            s.open( profile )
            started.append( s )
            s.start( on_frame )
            wait_for( lambda: counts[profile.stream_type()] )
        first = dict( counts )
        time.sleep( STREAM_TIME )
        streamed = { stream: counts[stream] - first[stream] for stream in counts }
    finally:
        for s in reversed( started ):
            s.stop()
            s.close()
    for stream, count in streamed.items():
        check.greater( count, 30 * STREAM_TIME * 0.8, f"{count} {stream} frames in {STREAM_TIME}s at 30 fps" )


@pytest.mark.parametrize( "with_color", [
    pytest.param( False, id="mask" ),
    pytest.param( True, id="mask-color", marks=[
        pytest.mark.known_issue( "RSDEV-18103", device="Dual RGB", device_type="USB",
            reason="no frames when the mask and Color start together" ),
        pytest.mark.known_issue( "RSDEV-18145", device="Dual RGB", device_type="GMSL",
            reason="the FW refuses the mask while Color streams" )] ) ] )
def test_rgb_mask_pipeline( test_device, sensor, with_color ):
    mask_profile( sensor, 30 )  # skips on FW without the mask
    dev, ctx = test_device
    select_floor( sensor )

    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.segmentation, int( rs.segmentation_output.rgb_mask ), 640, 360, rs.format.y8, 30 )
    expected = { rs.stream.segmentation }
    if with_color:
        cfg.enable_stream( rs.stream.color, 0 if find_color_sensor( dev ) else 1, 640, 360, rs.format.rgb8, 30 )
        expected.add( rs.stream.color )

    pipe = rs.pipeline( ctx )

    def complete_frameset():
        return { f.get_profile().stream_type() for f in pipe.wait_for_frames( TIMEOUT * 1000 ) } == expected

    pipe.start( cfg )
    try:
        # The first framesets may miss a stream while it starts
        assert wait_for( complete_frameset ), f"no frameset with {expected} within {TIMEOUT}s"
        complete = 0
        start = time.time()
        while time.time() - start < STREAM_TIME:
            complete += complete_frameset()
    finally:
        pipe.stop()
    log.info( f"{complete} complete framesets in {STREAM_TIME}s" )
    assert complete > 30 * STREAM_TIME * 0.8, f"{complete} framesets with {expected} in {STREAM_TIME}s at 30 fps"


def test_rgb_mask_excludes_mapping_streams( sensor ):
    profile = mask_profile( sensor, 30 )
    others = [p for p in sensor.profiles if p.stream_type() in
              ( rs.stream.occupancy, rs.stream.labeled_point_cloud, rs.stream.point_cloud )]
    assert others, "no other Mapping stream to combine with"
    for other in others[:1] + others[-1:]:
        with pytest.raises( RuntimeError, match="Segmentation" ):
            sensor.open( [profile, other] )
