# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Global Intent (intent_device): JSON checks done before anything is sent, set / get / clear, output and wire formats,
# opening an undeclared stream or eye, and the pipeline running under an Intent.

import json
import threading
from time import sleep
from rspy.timer import Timer
import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),   # not an intent device
    pytest.mark.device_type_exclude( "DDS" ),
    pytest.mark.requires( fw="7.63.58809.19650" ),   # FW that takes native formats and control states
]

declares_color = pytest.mark.known_issue( "RSDEV-17630", device_type="GMSL", fw_below="7.63.59017.20255", reason="FW does not take Color in an Intent over GMSL" )


def depth_profile( dev ):   # at 30 fps
    depth = dev.first_depth_sensor()
    return next( p.as_video_stream_profile() for p in depth.get_stream_profiles()
                 if p.stream_type() == rs.stream.depth and p.format() == rs.format.z16 and p.fps() == 30 )


def color_profile( dev, fmt ):   # at 30 fps, uncompressed by default; with its sensor (RGB Camera, or Stereo Module on Dual RGB)
    return next( ( s, p.as_video_stream_profile() ) for s in dev.query_sensors() for p in s.get_stream_profiles()
                 if p.stream_type() == rs.stream.color and p.format() == fmt and p.fps() == 30
                 and s.get_wire_formats( p )[0] not in ( rs.format.mjpeg, rs.format.h264 ) )


def stream_entry( p, stream="Depth", fmt="Z16" ):   # a profile, in the SDK names the Intent takes
    return { "stream": stream, "index": p.stream_index(), "output_format": fmt, "width": p.width(), "height": p.height(), "fps": p.fps() }


def rgb8_with_wires( dev ):   # a Color RGB8 profile that has a wire format to choose, with its sensor and wire formats
    sensor, p = color_profile( dev, rs.format.rgb8 )
    wires = sensor.get_wire_formats( p )
    if len( wires ) < 2:
        pytest.skip( f"Color RGB8 has one wire format: {wires}" )
    return sensor, p, wires


def format_name( f ):   # as the Intent names it, e.g. rs.format.nv12 -> "NV12"
    return str( f ).split( '.' )[1].upper()


def intent_json( *streams, sensor="Stereo Module", **fields ):
    return json.dumps( { "sensors": [ { "sensor": sensor, "streams": streams, **fields } ] } )


def set_with_depth( intent_dev, sensor, entry ):   # a Color entry, with Depth: on Dual RGB, older FW takes no Color 1 alone
    streams = { "Stereo Module": [ stream_entry( depth_profile( intent_dev ) ) ] }
    streams.setdefault( sensor.get_info( rs.camera_info.name ), [] ).append( entry )
    intent_dev.set_intent( json.dumps( { "sensors": [ { "sensor": k, "streams": v } for k, v in streams.items() ] } ) )


def wait_for_frame( sensor, *open_args ):   # opens with these, streams until a frame arrives, then stops and closes
    arrived = threading.Event()
    sensor.open( *open_args )
    try:
        sensor.start( lambda f: arrived.set() )
        try:
            assert arrived.wait( 5 ), f"no frame from {open_args}"
        finally:
            sensor.stop()
    finally:
        sensor.close()


def listed_streams( intent_dev ):   # of every sensor
    return [ s for sensor in json.loads( intent_dev.get_intent() )["sensors"] for s in sensor["streams"] ]


def listed_controls( intent_dev ):
    return { sensor["sensor"]: sensor["controls"] for sensor in json.loads( intent_dev.get_intent() )["sensors"] }


def ir_profiles( dev ):   # Infrared 1 and 2 Y8 profiles of the same size and rate
    irs = [ p.as_video_stream_profile() for p in dev.first_depth_sensor().get_stream_profiles()
            if p.stream_type() == rs.stream.infrared and p.format() == rs.format.y8 ]
    ir1 = next( p for p in irs if p.stream_index() == 1 )
    ir2 = next( p for p in irs if p.stream_index() == 2
                and ( p.width(), p.height(), p.fps() ) == ( ir1.width(), ir1.height(), ir1.fps() ) )
    return ir1, ir2


@pytest.fixture
def intent_dev( test_device ):
    dev, _ = test_device
    assert dev.is_intent_device()
    intent = dev.as_intent_device()
    # Until a released FW carries the Intent, its support is found at runtime
    try:
        intent.is_intent_set()
    except RuntimeError as e:
        pytest.skip( f"no Intent on this camera: {e}" )
    intent.clear_intent()
    yield intent
    intent.clear_intent()


def test_rejected_before_sending( intent_dev ):
    depth = stream_entry( depth_profile( intent_dev ) )
    for bad, why in [ ( "{", "not valid JSON" ),
                      ( '{"streams": []}', "unknown key" ),
                      ( '{"sensors": {}}', "expected an array" ),
                      ( intent_json( sensor="Stereo" ), "unknown sensor" ),
                      ( json.dumps( { "sensors": [ { "sensor": "Stereo Module" } ] * 2 } ), "listed twice" ),
                      ( intent_json( dict( depth, format="Z16" ) ), "unknown key" ),
                      ( intent_json( dict( depth, stream="Dept" ) ), "unknown name" ),
                      ( intent_json( dict( depth, stream="Gyro" ) ), "not a stream of Stereo Module" ),
                      ( intent_json( dict( depth, fps=7 ) ), r"Intent sensors\[0\]\.streams\[0\].*matches no profile" ),
                      ( intent_json( depth, { "stream": "Depth", "state": "disabled" } ), "listed twice" ),   # index 0 if left out
                      ( intent_json( dict( depth, state="off" ) ), 'expected "enabled" or "disabled"' ),
                      ( intent_json( dict( depth, wire_format="YUYV" ) ), "cannot be converted from YUYV, only from Z16" ),
                      ( intent_json( controls=[ { "option": "Exposure", "value": 1000 } ] ), r"Intent sensors\[0\]\.controls\[0\].*not a control of Stereo Module bound" ),
                      ( intent_json( controls=[ { "option": "Emitter On Off", "value": [1] } ] ), "expected a boolean" ) ]:
        with pytest.raises( RuntimeError, match=why ):
            intent_dev.set_intent( bad )
    assert not intent_dev.is_intent_set()


def check_is_streaming( intent_dev ):   # reported while a depth stream runs, and not before or after
    assert not intent_dev.is_streaming()
    depth = intent_dev.first_depth_sensor()
    depth.open( depth_profile( intent_dev ) )
    # The device can still be processing START when the host returns from start().
    arrived = threading.Event()
    depth.start( lambda f: arrived.set() )
    try:
        assert arrived.wait( 5 ), "no Depth frame"
        assert intent_dev.is_streaming()
    finally:
        depth.stop()
        depth.close()
    assert not intent_dev.is_streaming()


def test_is_streaming_under_intent( intent_dev ):
    intent_dev.set_intent( intent_json( stream_entry( depth_profile( intent_dev ) ) ) )
    check_is_streaming( intent_dev )


def test_is_streaming_without_intent( intent_dev ):
    check_is_streaming( intent_dev )


def test_set_get_clear( intent_dev ):
    assert listed_streams( intent_dev ) == []
    current = listed_controls( intent_dev )
    assert current["Stereo Module"], "every bound control is listed with its current value"

    entry = stream_entry( depth_profile( intent_dev ) )
    intent_dev.validate_intent( intent_json( entry ) )
    assert not intent_dev.is_intent_set()

    intent_dev.set_intent( intent_json( entry ) )
    assert intent_dev.is_intent_set()
    got = intent_dev.get_intent()
    log.debug( "Intent: %s", got )
    assert listed_streams( intent_dev ) == [ dict( entry, wire_format="Z16" ) ]
    assert listed_controls( intent_dev ) == current, "bound controls not listed keep their current values"

    intent_dev.set_intent( got )
    assert intent_dev.get_intent() == got

    intent_dev.clear_intent()
    assert not intent_dev.is_intent_set()


@declares_color
def test_formats_read_back( intent_dev ):
    # The camera gets the same wire format for both, so only the stored output format tells them apart
    wires = set()
    for name, fmt in [ ( "RGB8", rs.format.rgb8 ), ( "BGR8", rs.format.bgr8 ) ]:
        sensor, p = color_profile( intent_dev, fmt )
        entry = stream_entry( p, "Color", name )
        set_with_depth( intent_dev, sensor, entry )
        got, = [ s for s in listed_streams( intent_dev ) if s["stream"] == "Color" ]
        wires.add( got["wire_format"] )
        assert got == dict( entry, wire_format=format_name( sensor.get_wire_formats( p )[0] ) )
    assert len( wires ) == 1


@pytest.mark.known_issue( "RSDEV-17631", reason="FW refuses every Point Cloud stream in an Intent" )
@pytest.mark.parametrize( "name, fmt", [ ( "XYZ32F", rs.format.xyz32f ), ( "XYZRGB32F", rs.format.xyzrgb32f ) ] )
def test_point_cloud( intent_dev, name, fmt ):
    # 1280x720 is the size both have at the same rate. The camera gets both as Y8, so only the stored output format differs
    sensor, p = next( ( s, p.as_video_stream_profile() ) for s in intent_dev.query_sensors() for p in s.get_stream_profiles()
                      if p.stream_type() == rs.stream.point_cloud and p.format() == fmt and p.as_video_stream_profile().width() == 1280 )
    entry = stream_entry( p, "Point Cloud", name )
    intent_dev.set_intent( intent_json( entry, sensor=sensor.get_info( rs.camera_info.name ) ) )
    assert listed_streams( intent_dev ) == [ dict( entry, wire_format=format_name( sensor.get_wire_formats( p )[0] ) ) ]
    wait_for_frame( sensor, p )


@declares_color
def test_wire_formats( intent_dev ):
    # Each wire format Color RGB8 can be converted from that the device admits is declared, read back, and streamed from by
    # another application, which must find the declared wire format itself
    assert intent_dev.first_depth_sensor().get_wire_formats( depth_profile( intent_dev ) ) == [ rs.format.z16 ]
    sensor, p = color_profile( intent_dev, rs.format.rgb8 )
    wires = sensor.get_wire_formats( p )
    log.info( "Color RGB8 wire formats: %s", wires )
    for wire in wires:
        entry = dict( stream_entry( p, "Color", "RGB8" ), wire_format=format_name( wire ) )
        try:
            set_with_depth( intent_dev, sensor, entry )
        except RuntimeError as e:   # the device decides which wire formats it takes, but always the default
            assert wire != wires[0] and "rejected by the device" in str( e )
            assert not any( reason in str( e ).lower() for reason in ( "wrong state", "busy", "read only" ) )
            log.info( "%s: %s", format_name( wire ), e )
            continue
        got, = [ s for s in listed_streams( intent_dev ) if s["stream"] == "Color" ]
        assert got == entry
        other = next( d for d in rs.context().query_devices()
                      if d.get_info( rs.camera_info.serial_number ) == intent_dev.get_info( rs.camera_info.serial_number ) )
        other_sensor = next( s for s in other.query_sensors() if s.get_info( rs.camera_info.name ) == sensor.get_info( rs.camera_info.name ) )
        other_p = next( q for q in other_sensor.get_stream_profiles() if q.stream_type() == rs.stream.color
                        and stream_entry( q.as_video_stream_profile(), "Color", "RGB8" ) == stream_entry( p, "Color", "RGB8" ) and q.format() == p.format() )
        wait_for_frame( other_sensor, other_p )
        # After the other context closes Color, the device can still report streaming until STOP completes.
        timer = Timer( 3 )
        timer.start()
        while intent_dev.is_streaming():
            assert not timer.has_expired(), f"Color still active after closing {wire}"
            sleep( 0.02 )


@declares_color
def test_wire_format_against_intent( intent_dev ):
    # Opening a stream from another wire format than the Intent declares is refused before the camera is asked
    sensor, p, wires = rgb8_with_wires( intent_dev )
    set_with_depth( intent_dev, sensor, stream_entry( p, "Color", "RGB8" ) )
    with pytest.raises( RuntimeError, match=f"declared in the Intent from {format_name( wires[0] )}, not from {format_name( wires[1] )}" ):
        sensor.open( p, wires[1] )
        sensor.close()   # reached only if it opened
    wait_for_frame( sensor, p, wires[0] )   # naming the declared one opens


def test_disabled_stream( intent_dev ):
    # The same as a stream not listed, whatever its other fields hold
    p = depth_profile( intent_dev )
    ir, _ = ir_profiles( intent_dev )
    intent_dev.set_intent( intent_json( dict( stream_entry( p ), state="enabled" ),
                                        dict( stream_entry( ir, "Infrared", "Nope" ), state="disabled", fps=7, wire_format="YUYV" ),
                                        { "stream": "Infrared", "index": 2, "state": "disabled" } ) )
    assert [ s["stream"] for s in listed_streams( intent_dev ) ] == [ "Depth" ]
    with pytest.raises( RuntimeError, match="Infrared 1 is not declared" ):
        intent_dev.first_depth_sensor().open( ir )


def test_undeclared_stream_rejected( intent_dev ):
    p = depth_profile( intent_dev )
    intent_dev.set_intent( intent_json( stream_entry( p ) ) )
    depth = intent_dev.first_depth_sensor()
    ir = next( q for q in depth.get_stream_profiles() if q.stream_type() == rs.stream.infrared )
    with pytest.raises( RuntimeError, match="not declared" ):
        depth.open( ir )
    # The device refuses the other undeclared streams itself, at stream start, and the SDK reports why
    sensor, color = color_profile( intent_dev, rs.format.rgb8 )
    with pytest.raises( RuntimeError, match=r"refused by the device.*\(Color" ):
        sensor.open( color )
    depth.open( p )
    depth.close()


def test_control_state_refused( intent_dev ):
    # A bound control in another state than declared: the device refuses the first start and names the control
    depth = intent_dev.first_depth_sensor()
    p = depth_profile( intent_dev )
    emitter = depth.get_option( rs.option.emitter_on_off )
    intent_dev.set_intent( intent_json( stream_entry( p ),
                                        controls=[ { "option": "Emitter On Off", "value": not emitter } ] ) )
    with pytest.raises( RuntimeError, match=r"refused by the device.*\(Emitter On Off\)" ):
        depth.open( p )


@pytest.mark.parametrize( "eye", [ 1, 2 ] )
def test_single_eye( intent_dev, eye ):
    # Both eyes come from one native stream; the SDK alone keeps the undeclared eye closed
    irs = ir_profiles( intent_dev )
    declared, other = irs[eye - 1], irs[2 - eye]
    intent_dev.set_intent( intent_json( stream_entry( declared, "Infrared", "Y8" ) ) )
    depth = intent_dev.first_depth_sensor()
    with pytest.raises( RuntimeError, match=f"Infrared {3 - eye} is not declared" ):
        depth.open( other )
    depth.open( declared )
    depth.close()


def test_pipeline_as_intent( intent_dev ):
    pipe = rs.pipeline()
    cfg = rs.config()
    cfg.enable_device( intent_dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.depth )
    cfg.set_wire_format( rs.stream.depth, rs.format.z16 )   # declared and opened as named
    cfg.set_as_intent( True )
    profile = pipe.start( cfg )
    try:
        assert intent_dev.is_intent_set()
        assert [ s["stream"] for s in listed_streams( intent_dev ) ] == [ "Depth" ]
        pipe.wait_for_frames()
    finally:
        pipe.stop()
    assert not intent_dev.is_intent_set()


def test_pipeline_as_intent_wire_format( intent_dev ):
    # The Intent the pipeline sets declares the wire format named for it; the device decides whether it takes it
    _, p, wires = rgb8_with_wires( intent_dev )
    wire = wires[1]
    depth = depth_profile( intent_dev )
    cfg = rs.config()
    cfg.enable_device( intent_dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.depth, depth.width(), depth.height(), rs.format.z16, depth.fps() )
    cfg.enable_stream( rs.stream.color, p.stream_index(), p.width(), p.height(), rs.format.rgb8, p.fps() )
    cfg.set_wire_format( rs.stream.color, wire, p.stream_index() )
    cfg.set_as_intent( True )
    pipe = rs.pipeline()
    try:
        pipe.start( cfg )
    except RuntimeError as e:
        assert "rejected by the device" in str( e )
        log.info( "%s: %s", format_name( wire ), e )
        return
    try:
        color, = [ s for s in listed_streams( intent_dev ) if s["stream"] == "Color" ]
        assert color["wire_format"] == format_name( wire )
        assert pipe.wait_for_frames().first( rs.stream.color )
    finally:
        pipe.stop()

