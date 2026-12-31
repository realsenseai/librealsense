# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# GMSL Perception MUX: Object Detection (PD), Occupancy (OCC), the Labeled Point Cloud (LPCL) and, on FW that has it,
# the segmentation mask time-share the GMSL IR channel and are told apart by their metadata. They are streams of the
# one Perception sensor, each added with open(p) and removed with close([p]); the camera starts the shared capture with
# the first and stops it with the last.
# PD runs with OCC or an unsegmented LPCL: the camera refuses PD with a segmented LPCL, or with the mask.
# This file covers what is specific to the MUX; the stream lifecycles and the Occupancy input rules on every
# transport are in pytest-perception-streams.py.

import pytest
import pyrealsense2 as rs
import struct
import time
import pyrsutils as rsutils
from rspy.pytest.device_helpers import require_min_fw_version
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),
    pytest.mark.device_type( "GMSL" ),   # the MUX exists only over GMSL
    pytest.mark.requires( sensor="Perception" ),   # none with a driver/FW without the RSVL MUX
]

MIN_PD_FRAMES = 8                     # lifecycle minimum
MIN_OCC_FRAMES = 15                   # OCC runs at ~30 fps
MIN_LPCL_FRAMES = 15                  # LPCL runs at ~30 fps
MIN_MASK_FRAMES = 15                  # the segmentation mask runs at 15 fps
FRAME_TIMEOUT_S = 5                   # first frames of a fresh stream
SWITCH_S = 0.6                        # frames already in flight around an enable or disable
QUIET_S = 1.0                         # how long a disabled stream must stay silent
PD_ID, OCC_ID, LPCL_ID, POSE_ID, MASK_ID = 6, 7, 8, 13, 14   # stream ids of the camera's MUX control (HWMC 0xC0)
MUX_CONTROL, MUX_SET_ENABLE, MUX_GET_STATE = 0xC0, 1, 2


def close_sensors(dev):
    for s in dev.query_sensors():        # never hand the next test an open sensor
        for close in ( s.stop, s.close ):
            try:
                close()
            except RuntimeError:
                pass                     # not started/open, the normal path


@pytest.fixture
def device(test_device):
    dev, _ = test_device
    yield dev
    close_sensors( dev )


@pytest.fixture
def segmented_lpcl(device):
    """LPCL segmentation on, restored once no Mapping stream is open (only then is it writable)."""
    mapping = perception( device )
    original = mapping.get_option( rs.option.labeled_point_cloud_segmentation )
    mapping.set_option( rs.option.labeled_point_cloud_segmentation, 1 )   # FW 7.63 lets PD join an unsegmented LPCL
    yield
    close_sensors( device )
    mapping.set_option( rs.option.labeled_point_cloud_segmentation, original )


def sensor(dev, name):
    for s in dev.query_sensors():
        if s.get_info( rs.camera_info.name ) == name:
            return s
    return None


def perception(dev):
    return next( ( s for s in dev.query_sensors() if s.is_perception_sensor() ), None )


def is_3c(dev):
    return sensor( dev, 'RGB Camera' ) is not None   # 2C carries its colors on the Stereo Module


def profile(s, stream_type, fmt, w=1280, h=720, index=None):
    for p in s.get_stream_profiles():
        vp = p.as_video_stream_profile()
        if p.stream_type() == stream_type and p.format() == fmt and p.fps() == 30 and vp \
                and ( vp.width(), vp.height() ) == ( w, h ) and index in ( None, p.stream_index() ):
            return p
    pytest.skip( f"No {stream_type} {fmt} {w}x{h}@30" )


def pd_profile(dev):
    return next( p for p in perception( dev ).get_stream_profiles()
                 if p.stream_type() == rs.stream.object_detection and p.fps() == 30 )


def occ_profile(dev):
    return next( p for p in perception( dev ).get_stream_profiles()
                 if p.stream_type() == rs.stream.occupancy )


def lpcl_profile(dev):
    return next( p for p in perception( dev ).get_stream_profiles()
                 if p.stream_type() == rs.stream.labeled_point_cloud )


def pose_profile(dev):
    require_min_fw_version( dev, rsutils.version( "7.63.59017.0" ), "pose over GMSL" )
    p = next( ( p for p in perception( dev ).get_stream_profiles() if p.stream_type() == rs.stream.pose ), None )
    assert p, "no pose stream on FW with the tracker"
    return p


def mask_profile(dev):
    """Skips on FW without the mask. Not by version: FW numbers don't tell which builds have it"""
    mask = next( ( p for p in perception( dev ).get_stream_profiles() if p.stream_type() == rs.stream.segmentation ), None )
    if not mask:
        pytest.skip( "This FW offers no segmentation mask over GMSL" )
    assert mask.fps() == 15
    return mask


def mux_state(dev, stream_id):
    """(requested, applied, capture_active) as the camera reports it, or None if it rejects the query."""
    dp = rs.debug_protocol( dev )
    reply = bytes( dp.send_and_receive_raw_data( dp.build_command( MUX_CONTROL, 1, MUX_GET_STATE, stream_id, 0 ) ) )
    opcode, = struct.unpack_from( '<I', reply )
    return struct.unpack_from( '<III', reply, 4 ) if opcode == MUX_CONTROL and len( reply ) >= 16 else None


def wait_state(dev, stream_id, expected, timeout=2.):
    """The camera applies enables asynchronously; poll GET_STATE until it reports `expected` or the timeout passes."""
    deadline = time.monotonic() + timeout
    while True:
        state = mux_state( dev, stream_id )
        if state == expected or time.monotonic() > deadline:
            return state
        time.sleep( 0.1 )


def start_inputs(dev, extra=()):
    """Depth and Color, as an application runs them, plus any extra Stereo Module profiles; returns the started sensors."""
    stereo = dev.first_depth_sensor()
    stereo_profiles = [profile( stereo, rs.stream.depth, rs.format.z16 )] + list( extra )
    started = [stereo]
    if is_3c( dev ):
        rgb = sensor( dev, 'RGB Camera' )
        rgb.open( profile( rgb, rs.stream.color, rs.format.rgb8 ) )
        rgb.start( lambda f: None )
        started.append( rgb )
    else:
        # Dual RGB: both colors ride the Stereo Module
        stereo_profiles += [profile( stereo, rs.stream.color, rs.format.nv12, index=i ) for i in ( 1, 2 )]
    stereo.open( stereo_profiles )
    stereo.start( lambda f: None )
    return started


def stop(sensors):
    for s in sensors:
        s.stop()
        s.close()


class Collector:
    """Frames per stream type, with the checks this file needs taken at arrival."""
    def __init__(self):
        self.frames = {}
    def __call__(self, f):
        info = { 'time': time.monotonic(), 'size': f.get_data_size() }
        if f.is_object_detection_frame():
            info['magic'] = bytes( f.get_data() )[:4]
        if f.get_profile().stream_type() == rs.stream.occupancy:
            md = rs.frame_metadata_value
            info['grid'] = tuple( f.get_frame_metadata( m ) if f.supports_frame_metadata( m ) else None
                                  for m in ( md.occupancy_grid_rows, md.occupancy_grid_columns ) )
            info['cells_ok'] = all( b <= 100 or b == 255 for b in bytes( f.get_data() ) )   # int8 [-1, 100]
            info['counter'] = f.get_frame_metadata( md.frame_counter ) if f.supports_frame_metadata( md.frame_counter ) else None
        if f.get_profile().stream_type() == rs.stream.labeled_point_cloud:
            md = rs.frame_metadata_value
            points = f.as_labeled_points()
            info['points'] = ( points.get_width(), points.get_height() )
            info['counter'] = f.get_frame_metadata( md.frame_counter ) if f.supports_frame_metadata( md.frame_counter ) else None
        self.frames.setdefault( f.get_profile().stream_type(), [] ).append( info )
    def count(self, stream_type, since=0.):
        return sum( 1 for i in self.frames.get( stream_type, [] ) if i['time'] >= since )
    def wait(self, stream_type, since, count, timeout=FRAME_TIMEOUT_S):
        deadline = time.monotonic() + timeout
        while self.count( stream_type, since ) < count and time.monotonic() < deadline:
            time.sleep( 0.05 )
        assert self.count( stream_type, since ) >= count, f"too few {stream_type} frames"


def test_perception_sensors_enumerate(device):
    pd = pd_profile( device )
    assert pd.format() == rs.format.y8 and pd.fps() == 30
    assert mux_state( device, PD_ID ) == ( 0, 0, 0 )
    occ = occ_profile( device ).as_video_stream_profile()
    assert ( occ.format(), occ.width(), occ.height(), occ.fps() ) == ( rs.format.y8, 320, 256, 30 )
    assert mux_state( device, OCC_ID ) == ( 0, 0, 0 )
    lpcl = lpcl_profile( device ).as_video_stream_profile()
    assert ( lpcl.format(), lpcl.width(), lpcl.height(), lpcl.fps() ) == ( rs.format.y8, 640, 360, 30 )
    assert mux_state( device, LPCL_ID ) == ( 0, 0, 0 )


def test_detection_distance(device):
    pd = perception( device )
    if not pd.supports( rs.option.object_detection_distance ):
        pytest.skip( "No Object Detection Distance on this FW" )
    inputs = start_inputs( device )
    pd.open( pd_profile( device ) )
    pd.start( lambda f: None )
    time.sleep( 1 )   # right after PD starts the camera reads the value back invalid, failing the set
    original = pd.get_option( rs.option.object_detection_distance )
    for value in ( 0, 1, original ):
        pd.set_option( rs.option.object_detection_distance, value )
        assert pd.get_option( rs.option.object_detection_distance ) == value
    pd.stop()
    pd.close()
    stop( inputs )


@pytest.mark.parametrize( 'get_profile, stream_id', [
    pytest.param( lpcl_profile, LPCL_ID, id="lpcl" ), pytest.param( mask_profile, MASK_ID, id="mask" ) ] )
def test_refused_on_a_smaller_capture(device, get_profile, stream_id):
    """The capture of LPCL or the segmentation mask is sized only when it starts first; neither can join one PD already sized."""
    larger = get_profile( device )
    pd, frames = perception( device ), Collector()
    pd.open( pd_profile( device ) )
    pd.start( frames )
    with pytest.raises( RuntimeError, match="larger GMSL capture" ):
        pd.open( larger )
    frames.wait( rs.stream.object_detection, time.monotonic(), MIN_PD_FRAMES )
    assert mux_state( device, stream_id )[0] == 0
    stop( [pd] )


def test_pd_refused_with_segmentation(device):
    """The segmentation mask runs alone on the MUX: the camera refuses PD, and the mask keeps streaming until it is closed."""
    mask, s, frames = mask_profile( device ), perception( device ), Collector()
    s.open( mask )
    s.start( frames )
    frames.wait( rs.stream.segmentation, time.monotonic(), MIN_MASK_FRAMES )
    with pytest.raises( RuntimeError, match="refused to start Object Detection" ):
        s.open( pd_profile( device ) )
    assert mux_state( device, PD_ID )[:2] == ( 0, 0 )
    frames.wait( rs.stream.segmentation, time.monotonic(), MIN_MASK_FRAMES )
    assert wait_state( device, MASK_ID, ( 1, 1, 1 ) ) == ( 1, 1, 1 )
    stop( [s] )
    assert wait_state( device, MASK_ID, ( 0, 0, 0 ) ) == ( 0, 0, 0 )


@pytest.mark.known_issue( "RSDEV-18356", fw="7.63.59186", fw_below="7.63.59277.20380", reason="the camera refuses to start the segmented LPCL" )
def test_pd_refused_with_segmented_lpcl(device, segmented_lpcl):
    """The camera refuses PD joining a running segmented LPCL, which keeps streaming.
    PD started first is refused before the camera (test_refused_on_a_smaller_capture)."""
    require_min_fw_version( device, rsutils.version( "7.62.0.0" ), "PD + LPCL refusal" )   # older FW lets PD join
    mapping, frames = perception( device ), Collector()
    mapping.open( lpcl_profile( device ) )
    mapping.start( frames )
    frames.wait( rs.stream.labeled_point_cloud, time.monotonic(), MIN_LPCL_FRAMES )
    with pytest.raises( RuntimeError, match="refused to start Object Detection" ):
        mapping.open( pd_profile( device ) )
    assert mux_state( device, PD_ID )[:2] == ( 0, 0 )
    since = time.monotonic() + SWITCH_S
    frames.wait( rs.stream.labeled_point_cloud, since, MIN_LPCL_FRAMES )
    assert frames.count( rs.stream.object_detection ) == 0
    assert wait_state( device, LPCL_ID, ( 1, 1, 1 ) ) == ( 1, 1, 1 )
    stop( [mapping] )
    assert wait_state( device, LPCL_ID, ( 0, 0, 0 ) ) == ( 0, 0, 0 )

    lpcl = frames.frames[rs.stream.labeled_point_cloud]
    assert all( i['size'] == 640 * 360 * 13 and i['points'] == ( 640, 360 ) for i in lpcl )
    assert all( i['counter'] is not None for i in lpcl ), "LPCL frames need their counter metadata"
    assert all( b['counter'] > a['counter'] for a, b in zip( lpcl, lpcl[1:] ) )


@pytest.mark.parametrize( 'occ_first', [False, True] )
def test_pd_and_occ_independent(device, occ_first):
    """Each MUX member starts and stops on its own while the other keeps streaming, in either start order."""
    inputs = start_inputs( device )
    s, frames = perception( device ), Collector()

    def step(action, pd_on, occ_on):
        action()
        since = time.monotonic() + SWITCH_S
        for stream_type, on, count in ( ( rs.stream.object_detection, pd_on, MIN_PD_FRAMES ),
                                        ( rs.stream.occupancy, occ_on, MIN_OCC_FRAMES ) ):
            if on:
                frames.wait( stream_type, since, count )
        time.sleep( max( 0., since + QUIET_S - time.monotonic() ) )
        for stream_type, on in ( ( rs.stream.object_detection, pd_on ), ( rs.stream.occupancy, occ_on ) ):
            if not on:
                assert frames.count( stream_type, since ) == 0, f"disabled {stream_type} still delivers frames"
        active = int( pd_on or occ_on )
        assert wait_state( device, PD_ID, ( int( pd_on ), int( pd_on ), active ) ) == ( int( pd_on ), int( pd_on ), active )
        assert wait_state( device, OCC_ID, ( int( occ_on ), int( occ_on ), active ) ) == ( int( occ_on ), int( occ_on ), active )

    first, second = ( occ_profile( device ), pd_profile( device ) ) if occ_first else ( pd_profile( device ), occ_profile( device ) )
    pd_only, occ_only = ( False, True ) if occ_first else ( True, False )   # (PD on, OCC on) with the first stream alone
    step( lambda: ( s.open( first ), s.start( frames ) ), pd_only, occ_only )
    step( lambda: s.open( second ), True, True )   # joins the streaming sensor without another start()
    step( lambda: s.close( [first] ), occ_only, pd_only )
    step( lambda: s.close( [second] ), False, False )   # the last stream stops and closes the sensor
    stop( inputs )

    pd_frames, occ = frames.frames[rs.stream.object_detection], frames.frames[rs.stream.occupancy]
    assert all( i['size'] == 2347 and i['magic'] == b'ODET' for i in pd_frames )   # GMSL pads PD to the profile
    assert all( i['size'] == 320 * 256 for i in occ )
    assert all( i['grid'] == ( 256, 320 ) for i in occ ), "OCC frames need their occupancy metadata"
    assert all( i['cells_ok'] for i in occ )
    assert all( i['counter'] is not None for i in occ ), "OCC counter validity is independent of source timestamp"
    assert all( b['counter'] > a['counter'] for a, b in zip( occ, occ[1:] ) )


def test_stale_request_cleared(device):
    """A stream request another client left behind is cleared when the SDK starts the capture."""
    dp = rs.debug_protocol( device )
    dp.send_and_receive_raw_data( dp.build_command( MUX_CONTROL, 1, MUX_SET_ENABLE, OCC_ID, 1 ) )
    assert mux_state( device, OCC_ID )[0] == 1
    inputs = start_inputs( device )
    pd = perception( device )
    pd.open( pd_profile( device ) )
    pd.start( lambda f: None )
    assert mux_state( device, OCC_ID )[0] == 0   # cleared before the capture starts
    pd.stop()
    pd.close()
    stop( inputs )


@pytest.mark.parametrize( 'width, height', [(640, 360), (1280, 720)] )
def test_ir_only_rejected_while_occupancy_runs(device, width, height):
    """The shared GMSL capture owner rejects IR before committing it; OCCG keeps streaming."""
    stereo = device.first_depth_sensor()
    ir = profile( stereo, rs.stream.infrared, rs.format.y8, w=width, h=height, index=1 )
    mapping, frames = perception( device ), Collector()
    mapping.open( occ_profile( device ) )
    mapping.start( frames )
    frames.wait( rs.stream.occupancy, time.monotonic(), MIN_OCC_FRAMES )
    with pytest.raises( RuntimeError, match="IR channel" ):
        stereo.open( [ir] )
    frames.wait( rs.stream.occupancy, time.monotonic(), MIN_OCC_FRAMES )
    assert wait_state( device, OCC_ID, (1, 1, 1) ) == (1, 1, 1)
    mapping.stop()
    mapping.close()


def test_ir_and_perception_exclude_each_other(device):
    """IR and Perception share the GMSL IR channel."""
    stereo = device.first_depth_sensor()
    ir = profile( stereo, rs.stream.infrared, rs.format.y8, index=1 )   # same resolution as depth
    inputs = start_inputs( device, [ir] )
    with pytest.raises( RuntimeError, match="IR channel" ):
        perception( device ).open( pd_profile( device ) )
    assert mux_state( device, PD_ID ) == ( 0, 0, 0 )
    stop( inputs )

    inputs = start_inputs( device )
    pd = perception( device )
    pd.open( pd_profile( device ) )
    pd.start( lambda f: None )
    stop( inputs )
    with pytest.raises( RuntimeError, match="IR channel" ):
        start_inputs( device, [ir] )
    pd.stop()
    pd.close()


def test_pose_offered_when_the_camera_has_it(device):
    """The pose stream is there exactly when the camera knows the pose member."""
    offered = any( p.stream_type() == rs.stream.pose for p in perception( device ).get_stream_profiles() )
    assert offered == ( is_3c( device ) and mux_state( device, POSE_ID ) is not None )


@pytest.mark.device_exclude( "Dual RGB" )   # the tracker sends no pose in dual RGB
def test_pd_right_after_pose(device):
    """Closing the pose returns once the camera stopped its tracker, so another stream can open at once."""
    pose, pd = pose_profile( device ), pd_profile( device )
    s, frames = perception( device ), Collector()
    for _ in range( 3 ):
        s.open( pose )
        s.start( lambda f: None )
        assert mux_state( device, POSE_ID ) == ( 1, 1, 1 )
        stop( [s] )
        assert mux_state( device, POSE_ID ) == ( 0, 0, 0 )
        since = time.monotonic()
        s.open( pd )
        s.start( frames )
        frames.wait( rs.stream.object_detection, since, MIN_PD_FRAMES )
        stop( [s] )


@pytest.mark.device_exclude( "Dual RGB" )   # the tracker sends no pose in dual RGB
def test_ir_and_pose_exclude_each_other(device):
    pose = pose_profile( device )
    stereo, s = device.first_depth_sensor(), perception( device )
    ir = profile( stereo, rs.stream.infrared, rs.format.y8, index=1 )
    stereo.open( [ir] )
    stereo.start( lambda f: None )
    with pytest.raises( RuntimeError, match="IR channel" ):
        s.open( pose )
    assert mux_state( device, POSE_ID ) == ( 0, 0, 0 )
    stop( [stereo] )

    s.open( pose )
    s.start( lambda f: None )
    with pytest.raises( RuntimeError, match="IR channel" ):
        stereo.open( [ir] )
    assert mux_state( device, POSE_ID ) == ( 1, 1, 1 )
    stop( [s] )
