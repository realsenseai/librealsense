# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D585 segmentation over USB and GMSL: the Class option, and the RGB-D mask stream (RS2_STREAM_SEGMENTATION).
# The mask tests skip on FW that offers no mask: over USB STREAM_SELECT is below 4, over GMSL the IR
# node has no record for it. The mask content depends on the scene: only its values are checked.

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
FPS = 15            # the only rate the mask is offered at
FLOOR = 1 << int( rs.segmentation_class.floor )             # as the Class option and the metadata hold it
MASK_LABELS = { 0, int( rs.segmentation_class.floor ) + 1 }  # no class, floor
MASK_FAILS = pytest.mark.known_issue( "RSDEV-18356", fw="7.63.59186", reason="the mask stream delivers no frames" )


def perception( dev ):
    return next( s for s in dev.query_sensors() if s.supports( rs.option.segmentation_class ) )


def mask_profiles( sensor ):
    return [p for p in sensor.profiles if p.stream_type() == rs.stream.segmentation]


def mask_profile( sensor ):
    """Skips on FW without the mask. Not by version: FW numbers don't tell which builds have it"""
    profiles = mask_profiles( sensor )
    if not profiles:
        pytest.skip( "This FW offers no segmentation mask" )
    assert [( p.stream_index(), p.fps() ) for p in profiles] == [( 0, FPS )]
    return profiles[0]


def select_floor( sensor ):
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


def video_profile( sensor, stream, fmt, indexes=( 0, ) ):
    """:return: the 640x360 profile at the mask's rate"""
    return next( p for p in sensor.profiles
                 if p.stream_type() == stream and p.stream_index() in indexes and p.format() == fmt and p.fps() == FPS
                 and ( p.as_video_stream_profile().width(), p.as_video_stream_profile().height() ) == ( 640, 360 ) )


def color_profile( dev ):
    """:return: the color sensor and its 640x360 profile, the size the mask runs beside"""
    s = find_color_sensor( dev ) or dev.first_depth_sensor()
    return s, video_profile( s, rs.stream.color, rs.format.rgb8, indexes=( 0, 1 ) )


def check_both_stream( *streams ):
    """Starts two ( sensor, profile ), the second once the first delivers frames, and checks the frame count of both"""
    counts = { profile.stream_type(): 0 for _, profile in streams }

    def on_frame( f ):
        counts[f.get_profile().stream_type()] += 1

    started = []
    try:
        for s, profile in streams:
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
        check.greater( count, FPS * STREAM_TIME * 0.8, f"{count} {stream} frames in {STREAM_TIME}s at {FPS} fps" )


@pytest.fixture
def sensor( test_device ):
    dev, _ = test_device
    s = perception( dev )
    classes = s.get_option( rs.option.segmentation_class )
    yield s
    s.set_option( rs.option.segmentation_class, classes )


@pytest.fixture
def aligned_depth_off( test_device ):
    dev, _ = test_device
    s = dev.first_depth_sensor()
    option = rs.option.enable_aligned_depth
    if not s.supports( option ):
        yield
        return
    aligned = s.get_option( option )
    s.set_option( option, 0 )
    yield
    s.set_option( option, aligned )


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


def test_rgbd_mask_extrinsics( test_device, sensor, aligned_depth_off ):
    """The mask lines up with the color image it is built from (Color 1 in dual RGB), so it has the same extrinsics.
    Aligned depth has the extrinsics of color too, which would hide a mask registered as depth"""
    mask = mask_profile( sensor )
    dev, _ = test_device
    color_sensor = find_color_sensor( dev ) or dev.first_depth_sensor()
    color = next( p for p in color_sensor.profiles
                  if p.stream_type() == rs.stream.color and p.stream_index() in ( 0, 1 ) )
    depth = next( p for p in dev.first_depth_sensor().profiles if p.stream_type() == rs.stream.depth )

    mask_to_color = mask.get_extrinsics_to( color )
    assert mask_to_color.rotation == [1, 0, 0, 0, 1, 0, 0, 0, 1]
    assert mask_to_color.translation == [0, 0, 0]

    mask_to_depth, color_to_depth = mask.get_extrinsics_to( depth ), color.get_extrinsics_to( depth )
    assert mask_to_depth.rotation == pytest.approx( color_to_depth.rotation )
    assert mask_to_depth.translation == pytest.approx( color_to_depth.translation )


@MASK_FAILS
def test_rgbd_mask_streams( sensor ):
    profile = mask_profile( sensor )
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
    check.greater( count, FPS * STREAM_TIME * 0.8, f"{count} frames in {STREAM_TIME}s at {FPS} fps" )
    for i, ( stream, index, shape, size, labels, md ) in enumerate( frames ):
        check.equal( ( stream, index ), ( rs.stream.segmentation, 0 ), f"frame {i}" )
        check.equal( shape, ( 640, 360 ), f"frame {i} is not a 640x360 video frame" )
        check.equal( size, 640 * 360, f"frame {i} size" )
        check.is_true( labels <= MASK_LABELS, f"frame {i}: labels {labels}" )
        check.equal( md[rs.frame_metadata_value.segmentation_mode], 1, f"frame {i} mode" )
        check.equal( md[rs.frame_metadata_value.segmentation_classes], FLOOR, f"frame {i} classes" )
        check.is_not_none( md[rs.frame_metadata_value.color_frame_counter], f"frame {i} color frame counter" )
    log.info( f"{count} mask frames in {STREAM_TIME}s at {FPS} fps" )


@MASK_FAILS
@pytest.mark.known_issue( "RSDEV-18145", device="Dual RGB", device_type="GMSL",
    reason="the FW refuses the mask while Color streams" )
def test_rgbd_mask_with_color( test_device, sensor ):
    """The mask beside the color image it is built from. Color streams first: in dual RGB over USB the FW refuses
    Color after the mask, and sends no mask frame when the mask opens before the first color frame"""
    mask = mask_profile( sensor )
    dev, _ = test_device
    color_sensor, color = color_profile( dev )
    select_floor( sensor )
    check_both_stream( ( color_sensor, color ), ( sensor, mask ) )


@pytest.mark.parametrize( "depth_first", [
    pytest.param( False, id="mask-depth", marks=[
        pytest.mark.known_issue( "RSDEV-18517", device_type="USB", reason="the FW refuses Depth while the mask streams" ),
        pytest.mark.known_issue( "RSDEV-18517", device_type="GMSL", run=False,
            reason="the mask can stay on after both close, until a hardware reset" )] ),
    pytest.param( True, id="depth-mask", marks=[
        pytest.mark.known_issue( "RSDEV-18517", device_type="USB", reason="the FW refuses the mask while Depth streams" ),
        pytest.mark.known_issue( "RSDEV-18517", device="Dual RGB", device_type="GMSL",
            reason="the FW refuses the mask while Depth streams" ),
        pytest.mark.known_issue( "RSDEV-18146", device_type="GMSL",
            reason="no mask frames and no error when Depth streams first" )] ) ] )
def test_rgbd_mask_with_depth( test_device, sensor, depth_first ):
    """The mask beside the depth it is built from, in both start orders"""
    mask = mask_profile( sensor )
    dev, _ = test_device
    depth_sensor = dev.first_depth_sensor()
    depth = video_profile( depth_sensor, rs.stream.depth, rs.format.z16 )
    select_floor( sensor )
    streams = [( sensor, mask ), ( depth_sensor, depth )]
    check_both_stream( *( reversed( streams ) if depth_first else streams ) )


@pytest.mark.parametrize( "with_color", [
    pytest.param( False, id="mask", marks=MASK_FAILS ),
    pytest.param( True, id="mask-color", marks=[
        pytest.mark.known_issue( "RSDEV-18103", device="Dual RGB", device_type="USB",
            reason="no frames when the mask and Color start together" ),
        pytest.mark.known_issue( "RSDEV-18145", device="Dual RGB", device_type="GMSL",
            reason="the FW refuses the mask while Color streams" ),
        MASK_FAILS] ) ] )
def test_rgbd_mask_pipeline( test_device, sensor, with_color ):
    mask_profile( sensor )  # skips on FW without the mask
    dev, ctx = test_device
    select_floor( sensor )

    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.segmentation, 640, 360, rs.format.y8, FPS )
    expected = { rs.stream.segmentation }
    if with_color:
        cfg.enable_stream( rs.stream.color, 0 if find_color_sensor( dev ) else 1, 640, 360, rs.format.rgb8, FPS )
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
    assert complete > FPS * STREAM_TIME * 0.8, f"{complete} framesets with {expected} in {STREAM_TIME}s at {FPS} fps"


def test_rgbd_mask_excludes_mapping_streams( sensor ):
    profile = mask_profile( sensor )
    others = [p for p in sensor.profiles if p.stream_type() in
              ( rs.stream.occupancy, rs.stream.labeled_point_cloud, rs.stream.point_cloud )]
    assert others, "no other Mapping stream to combine with"
    for other in others[:1] + others[-1:]:
        with pytest.raises( RuntimeError, match="Segmentation" ):
            sensor.open( [profile, other] )


@MASK_FAILS
def test_rgbd_mask_and_xyz_cloud_switch( sensor ):
    """Over USB the mask and the 640x360 XYZ cloud share the Labeled PCL transport, told apart only by STREAM_SELECT. They
    don't open together, and one after the other on one sensor, each start delivers its own frames"""
    mask = mask_profile( sensor )
    if not sensor.supports( rs.option.point_cloud_segmentation ):
        pytest.skip( "This FW has no 640x360 XYZ point cloud" )
    cloud = next( p for p in sensor.profiles if p.stream_type() == rs.stream.point_cloud
                  and p.format() == rs.format.xyz32f and p.as_video_stream_profile().height() == 360 )
    with pytest.raises( RuntimeError, match="Segmentation" ):
        sensor.open( [mask, cloud] )

    mask_frame = ( rs.stream.segmentation, rs.format.y8, "video", 640 * 360 )
    cloud_frame = ( rs.stream.point_cloud, rs.format.xyz32f, "points", 640 * 360 * 12 )
    for profile, expected in ( ( mask, mask_frame ), ( cloud, cloud_frame ), ( mask, mask_frame ) ):
        frames = []

        def on_frame( f ):
            kind = "points" if f.is_points() else "video" if f.is_video_frame() else "other"
            frames.append( ( f.get_profile().stream_type(), f.get_profile().format(), kind, f.get_data_size() ) )

        sensor.open( profile )
        try:
            sensor.start( on_frame )
            try:
                assert wait_for( lambda: len( frames ) >= 10 ), f"{len( frames )} frames of {profile} within {TIMEOUT}s"
            finally:
                sensor.stop()
        finally:
            sensor.close()
        assert set( frames ) == { expected }, f"frames of {profile}"


@MASK_FAILS
@pytest.mark.known_issue( "RSDEV-18145", device="Dual RGB", device_type="GMSL",
    reason="the FW refuses the mask while Color streams" )
def test_rgbd_mask_record_playback( test_device, sensor, tmp_path ):
    """The mask and the color beside it play back byte for byte. Color starts first, as in test_rgbd_mask_with_color"""
    mask = mask_profile( sensor )
    dev, _ = test_device
    color_sensor, color = color_profile( dev )
    select_floor( sensor )

    path = str( tmp_path / "mask.db3" )
    names = [s.get_info( rs.camera_info.name ) for s in ( color_sensor, sensor )]
    streams = ( rs.stream.color, rs.stream.segmentation )

    def stream_from( device, profiles, done ):
        """:return: per stream, the profile and bytes of each frame by its number"""
        frames = { stream: {} for stream in streams }

        def on_frame( f ):
            p = f.get_profile()
            frames[p.stream_type()][f.get_frame_number()] = ( p.stream_index(), p.fps(), p.format(), bytes( f.get_data() ) )

        started = []
        try:
            for name, stream, profile in zip( names, streams, profiles ):
                s = next( s for s in device.query_sensors() if s.get_info( rs.camera_info.name ) == name )
                s.open( profile or next( p for p in s.get_stream_profiles() if p.stream_type() == stream ) )
                started.append( s )
                s.start( on_frame )
                if profile:
                    assert wait_for( lambda: frames[stream] ), f"no {stream} frame within {TIMEOUT}s"
            if device.is_playback():
                device.as_playback().resume()
            assert wait_for( lambda: done( frames ) ), f"{ { str( k ): len( v ) for k, v in frames.items() } } frames in {TIMEOUT}s"
        finally:
            for s in reversed( started ):
                s.stop()
                s.close()
        return frames

    recorder = rs.recorder( path, dev )
    recorded = stream_from( recorder, ( color, mask ), lambda frames: len( frames[rs.stream.segmentation] ) >= FPS )
    recorder = None  # closes the file

    player = rs.context().load_device( path )
    player.as_playback().set_real_time( False )
    player.as_playback().pause()  # until both sensors stream: frames of a sensor not started yet are dropped
    played = stream_from( player, ( None, None ), lambda frames: all( len( frames[s] ) >= len( recorded[s] ) for s in streams ) )
    for stream in streams:
        assert played[stream].keys() == recorded[stream].keys(), f"{stream} frame numbers"
        assert played[stream] == recorded[stream], f"{stream} frames differ"
    log.info( f"{ { str( k ): len( v ) for k, v in played.items() } } frames played back" )
