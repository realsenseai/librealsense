# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Global Intent (intent_device): JSON checks done before anything is sent, set / get / clear, opening an undeclared
# stream or eye, and the pipeline running under an Intent.

import json
import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_exclude( "D585S" ),   # not an intent device
    pytest.mark.device_type_exclude( "DDS" ),
]


def depth_profile( dev ):
    depth = dev.first_depth_sensor()
    return next( p.as_video_stream_profile() for p in depth.get_stream_profiles()
                 if p.stream_type() == rs.stream.depth and p.format() == rs.format.z16 )


def stream_entry( p, stream="Depth", fmt="Z16" ):   # a profile, in the SDK names the Intent takes
    return { "stream": stream, "index": p.stream_index(), "format": fmt, "width": p.width(), "height": p.height(), "fps": p.fps() }


def ir_profiles( dev ):   # Infrared 1 and 2 Y8 profiles of the same size and rate
    irs = [ p.as_video_stream_profile() for p in dev.first_depth_sensor().get_stream_profiles()
            if p.stream_type() == rs.stream.infrared and p.format() == rs.format.y8 ]
    ir1 = next( p for p in irs if p.stream_index() == 1 )
    ir2 = next( p for p in irs if p.stream_index() == 2
                and ( p.width(), p.height(), p.fps() ) == ( ir1.width(), ir1.height(), ir1.fps() ) )
    return ir1, ir2


# Until the FW takes native formats and native control states, it rejects the SDK's declarations
fw_takes_native = pytest.mark.known_issue( "RSDEV-15834", reason="FW expects SDK format names and boolean Sync states" )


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
    p = depth_profile( intent_dev )
    for bad, why in [ ( "{", "not valid JSON" ),
                      ( '{"stream": []}', "unknown key" ),
                      ( json.dumps( { "streams": [ dict( stream_entry( p ), stream="Dept" ) ] } ), "unknown name" ),
                      ( json.dumps( { "streams": [ dict( stream_entry( p ), fps=7 ) ] } ), "matches no profile" ),
                      ( '{"controls": [{"sensor": "Stereo Module", "option": "Exposure", "value": 1000}]}', "not a control bound" ),
                      ( '{"controls": [{"sensor": "Stereo Module", "option": "Emitter On Off", "value": [1]}]}', "expected a boolean" ) ]:
        with pytest.raises( RuntimeError, match=why ):
            intent_dev.set_intent( bad )
    assert not intent_dev.is_intent_set()


def check_is_streaming( intent_dev ):   # reported while a depth stream runs, and not before or after
    assert not intent_dev.is_streaming()
    depth = intent_dev.first_depth_sensor()
    depth.open( depth_profile( intent_dev ) )
    depth.start( lambda f: None )
    try:
        assert intent_dev.is_streaming()
    finally:
        depth.stop()
        depth.close()
    assert not intent_dev.is_streaming()


@fw_takes_native
def test_is_streaming_under_intent( intent_dev ):
    intent_dev.set_intent( json.dumps( { "streams": [ stream_entry( depth_profile( intent_dev ) ) ] } ) )
    check_is_streaming( intent_dev )


@pytest.mark.known_issue( "RSDEV-17701", reason="FW reports no running streams in its Intent status while no Intent is set" )
def test_is_streaming_without_intent( intent_dev ):
    check_is_streaming( intent_dev )


@fw_takes_native
def test_set_get_clear( intent_dev ):
    unset = json.loads( intent_dev.get_intent() )
    assert unset["streams"] == []
    assert unset["controls"], "every bound control is listed with its current value"

    p = depth_profile( intent_dev )
    declaration = { "streams": [ stream_entry( p ) ] }
    intent_dev.validate_intent( json.dumps( declaration ) )
    assert not intent_dev.is_intent_set()

    intent_dev.set_intent( json.dumps( declaration ) )
    assert intent_dev.is_intent_set()
    got = json.loads( intent_dev.get_intent() )
    log.debug( "Intent: %s", got )
    assert got["streams"] == declaration["streams"]
    assert got["controls"] == unset["controls"], "bound controls not listed keep their current values"

    intent_dev.clear_intent()
    assert not intent_dev.is_intent_set()


@fw_takes_native
def test_undeclared_stream_rejected( intent_dev ):
    p = depth_profile( intent_dev )
    intent_dev.set_intent( json.dumps( { "streams": [ stream_entry( p ) ] } ) )
    depth = intent_dev.first_depth_sensor()
    ir = next( q for q in depth.get_stream_profiles() if q.stream_type() == rs.stream.infrared )
    with pytest.raises( RuntimeError, match="not declared" ):
        depth.open( ir )
    # The device refuses the other undeclared streams itself, at stream start, and the SDK reports why
    sensor, color = next( ( s, q ) for s in intent_dev.query_sensors() for q in s.get_stream_profiles()
                          if q.stream_type() == rs.stream.color and q.format() == rs.format.rgb8 )
    with pytest.raises( RuntimeError, match=r"refused by the device.*\(Color" ):
        sensor.open( color )
    depth.open( p )
    depth.close()


@fw_takes_native
def test_control_state_refused( intent_dev ):
    # A bound control in another state than declared: the device refuses the first start and names the control
    depth = intent_dev.first_depth_sensor()
    p = next( q for q in depth.get_stream_profiles() if q.stream_type() == rs.stream.depth and q.format() == rs.format.z16 and q.fps() == 30 )
    emitter = depth.get_option( rs.option.emitter_on_off )
    intent_dev.set_intent( json.dumps( { "streams": [ stream_entry( p.as_video_stream_profile() ) ],
                                         "controls": [ { "sensor": "Stereo Module", "option": "Emitter On Off", "value": not emitter } ] } ) )
    with pytest.raises( RuntimeError, match=r"refused by the device.*\(Emitter On Off\)" ):
        depth.open( p )


@fw_takes_native
@pytest.mark.parametrize( "eye", [ 1, 2 ] )
def test_single_eye( intent_dev, eye ):
    # Both eyes come from one native stream; the SDK alone keeps the undeclared eye closed
    irs = ir_profiles( intent_dev )
    declared, other = irs[eye - 1], irs[2 - eye]
    intent_dev.set_intent( json.dumps( { "streams": [ stream_entry( declared, "Infrared", "Y8" ) ] } ) )
    depth = intent_dev.first_depth_sensor()
    with pytest.raises( RuntimeError, match=f"Infrared {3 - eye} is not declared" ):
        depth.open( other )
    depth.open( declared )
    depth.close()


@fw_takes_native
def test_pipeline_as_intent( intent_dev ):
    pipe = rs.pipeline()
    cfg = rs.config()
    cfg.enable_device( intent_dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.depth )
    cfg.set_as_intent( True )
    profile = pipe.start( cfg )
    try:
        assert intent_dev.is_intent_set()
        declared = json.loads( intent_dev.get_intent() )["streams"]
        assert [ s["stream"] for s in declared ] == [ "Depth" ]
        pipe.wait_for_frames()
    finally:
        pipe.stop()
    assert not intent_dev.is_intent_set()

