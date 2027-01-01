# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Perception streams on D555/D585, over USB and GMSL, in 2C and 3C.
# Object Detection (PD), Occupancy, LPCL and Point Cloud run without host Depth or Color capture.
# With graph-rebuild firmware, Occupancy/LPCL can share any native Depth size at the Mapping frame rate.

import itertools
import pytest
import pyrealsense2 as rs
import numpy as np
import cv2
import os
import re
import struct
import time
import pyrsutils as rsutils
from rspy.pytest.device_helpers import require_min_driver_version, require_min_fw_version
from perception_helper import FRAME_TIMEOUT_S, device, close_sensors, perception, stereo_profile, depth, start, stop, first_frames
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D555", "D585" ),
    pytest.mark.device_type_exclude( "DDS" ),   # SDK admission rules are USB/GMSL-only
    pytest.mark.device_exclude( "D585S" ),   # the safety SKU has no perception sensor
    pytest.mark.context( "nightly" ),
]

# For the segmented cases only: the same streams with segmentation off stay strict
SEGMENTATION_FAILS = pytest.mark.known_issue( "RSDEV-18356", device="D585", fw="7.63.59186",
                                              reason="segmented streams don't start or deliver no frames" )

MIN_FRAMES = { rs.stream.object_detection: 8,   # GMSL runs PD at ~15 fps
               rs.stream.occupancy: 15, rs.stream.labeled_point_cloud: 15, rs.stream.point_cloud: 10,   # PCL 1280x720 runs at 15 fps
               rs.stream.depth: 15, rs.stream.infrared: 15, rs.stream.color: 15 }
QUIET_S = 0.3             # how long a stopped stream must stay silent
SDK_REJECT_S = 1.0        # a camera refusal takes longer
ODET_HEADER = 20          # magic, version, type, flags, payload size, spare, crc
ODET_PAYLOAD_MIN = 23     # payload header of a result with no detections
XYZRGB = np.dtype( [( 'x', '<f4' ), ( 'y', '<f4' ), ( 'z', '<f4' ), ( 'b', 'u1' ), ( 'g', 'u1' ), ( 'r', 'u1' ), ( 'a', 'u1' )] )
XYZRGB_FRAMES = 5         # enough to check content at any XYZRGB rate
COLOR_LEVELS = 8          # the FW and the SDK convert NV12 to RGB separately
MD = rs.frame_metadata_value


def is_gmsl(dev):
    return dev.get_info( rs.camera_info.connection_type ) == 'GMSL'


def is_2c(dev):
    return not any( s.get_info( rs.camera_info.name ) == 'RGB Camera' for s in dev.query_sensors() )


def colors(dev, fps):
    return [stereo_profile( dev, rs.stream.color, rs.format.nv12, 640, 360, fps, index=i ) for i in ( 1, 2 )]


class Collector:
    """Frames with what the checks need, taken at arrival."""
    def __init__(self):
        self.frames = []
    def __call__(self, f):
        profile = f.get_profile()
        stream_type = profile.stream_type()
        info = { 'time': time.monotonic(), 'type': stream_type, 'index': profile.stream_index(), 'size': f.get_data_size(),
                 'host': f.get_frame_timestamp_domain() == rs.timestamp_domain.system_time }
        if stream_type == rs.stream.object_detection:
            head = bytes( f.get_data() )[:ODET_HEADER]
            info.update( magic=head[:4], payload=struct.unpack_from( '<I', head, 8 )[0], number=f.get_frame_number() )
        else:
            md = lambda m: f.get_frame_metadata( m ) if f.supports_frame_metadata( m ) else None
            info.update( counter=md( MD.frame_counter ), depth=md( MD.depth_frame_counter ) )
            if stream_type == rs.stream.occupancy:
                info.update( grid=( md( MD.occupancy_grid_rows ), md( MD.occupancy_grid_columns ) ) )
            elif stream_type == rs.stream.labeled_point_cloud:
                points = f.as_labeled_points()
                info.update( points=( points.get_width(), points.get_height() ) )
            elif stream_type == rs.stream.point_cloud:
                info.update( format=f.get_profile().format(), occlusion=md( MD.pcl_occlusion_removal ),
                             segmentation=( md( MD.segmentation_mode ), md( MD.segmentation_classes ) ) )
                if f.is_colored_points():
                    v = np.asanyarray( f.as_colored_points().get_colored_vertices() ).view( XYZRGB )
                    colored = v['a'] == 255
                    info.update( points=len( v ), colored=int( colored.sum() ),
                                 color_delta=md( MD.color_sync_delta ),
                                 alpha_ok=bool( np.all( colored | ( v['a'] == 0 ) ) ),
                                 colors_on_depth=bool( np.all( v['z'][colored] > 0 ) ),
                                 uncolored_black=not any( v[c][~colored].any() for c in 'bgr' ) )
                else:
                    info.update( points=f.as_points().size() )
        self.frames.append( info )
    def of(self, stream_type, since=0., index=None):
        return [i for i in self.frames if i['type'] == stream_type and i['time'] >= since and index in ( None, i['index'] )]
    def wait(self, stream_type, since, count=None, timeout=FRAME_TIMEOUT_S, index=None):
        """The frames since `since`, once at least `count` arrived; fails on timeout."""
        count = count or MIN_FRAMES[stream_type]
        deadline = time.monotonic() + timeout
        while len( self.of( stream_type, since, index ) ) < count and time.monotonic() < deadline:
            time.sleep( 0.05 )
        frames = self.of( stream_type, since, index )
        assert len( frames ) >= count, f"{len( frames )} {stream_type} frames (index {index}), expected {count}"
        return frames


def check_depth_reference(dev, frames, *, public):
    if rsutils.version( dev.get_info( rs.camera_info.firmware_version ) ) < rsutils.version( "7.63.58837" ):
        return  # Earlier firmware could expose an internal request ID.
    if public:
        # A skipped source frame can still lack a reference.
        assert any( i['depth'] is not None for i in frames ), "no Mapping frame references public Depth"
    else:
        assert all( i['depth'] is None for i in frames ), "private Depth must not have a public frame reference"


def check_content(dev, profile, frames):
    if profile.stream_type() == rs.stream.object_detection:
        # USB sends the exact result length, GMSL pads it to the profile size; the header declares the valid part
        assert all( i['magic'] == b'ODET' and ODET_PAYLOAD_MIN <= i['payload'] <= i['size'] - ODET_HEADER for i in frames )
        assert all( b['number'] > a['number'] for a, b in zip( frames, frames[1:] ) )
        return
    vp = profile.as_video_stream_profile()
    if profile.stream_type() == rs.stream.labeled_point_cloud:
        assert all( i['points'] == ( vp.width(), vp.height() ) for i in frames )
    elif profile.stream_type() == rs.stream.point_cloud:
        assert all( i['points'] == vp.width() * vp.height() and i['format'] == profile.format() for i in frames )
        if profile.format() == rs.format.xyzrgb32f:
            assert all( i['size'] == XYZRGB.itemsize * i['points'] for i in frames )
            assert all( i['alpha_ok'] and i['colors_on_depth'] and i['uncolored_black'] for i in frames ), \
                "alpha is 0xFF or 0, and only points with depth have a color"
            assert any( i['colored'] for i in frames ), "no colored point"
            # Cache-only Color has no public frame counter; its capture delta is still reported.
            assert all( i['color_delta'] is not None for i in frames if i['colored'] ), "a colored cloud has its Color capture delta"
    else:
        assert all( i['grid'] == ( vp.height(), vp.width() ) for i in frames ), "grids need their occupancy metadata"
    check_depth_reference( dev, frames, public=False )
    if is_gmsl( dev ):   # over USB the FW reports counter 0 on every grid until its fix lands
        assert all( i['counter'] is not None for i in frames )
        assert all( b['counter'] > a['counter'] for a, b in zip( frames, frames[1:] ) )


def settle_depth(dev):
    """FW (base too): after Object Detection streamed with Occupancy/LPCL, Point Cloud and the next Depth start stay
    without frames until Depth streams once. Stream it until it does, so a test does not depend on the one before."""
    stereo = dev.first_depth_sensor()
    profile = next( p for p in stereo.get_stream_profiles() if p.stream_type() == rs.stream.depth and p.is_default() )
    for attempt in range( 2 ):
        frames = Collector()
        start( stereo, profile, frames )
        deadline = time.monotonic() + FRAME_TIMEOUT_S
        while not frames.of( rs.stream.depth ) and time.monotonic() < deadline:
            time.sleep( 0.05 )
        stop( stereo )
        if frames.of( rs.stream.depth ):
            return
    pytest.fail( "Depth gives no frames after two starts" )


def rejected(sensor, profiles, frames, match=None):
    """True when the SDK refuses the start quickly, before the camera is involved."""
    begin = time.monotonic()
    with pytest.raises( RuntimeError, match=match ):
        start( sensor, profiles, frames )
    return time.monotonic() - begin < SDK_REJECT_S


@pytest.mark.parametrize( 'stream', ['object_detection', 'occupancy', 'labeled_point_cloud', 'point_cloud'] )
def test_standalone_lifecycle(device, stream):
    """Runs with no other capture, resumes after stop, and a second session starts after the first one closed."""
    if "D555" in device.get_info( rs.camera_info.name ):
        pytest.skip( "Perception lifecycle metadata checks are D585-only" )
    if stream == 'labeled_point_cloud':
        require_min_fw_version( device, rsutils.version( "7.62.0.0" ), "labeled point cloud" )   # older FW has no LPCL stream
    if stream == 'point_cloud':  # older FW publishes the profiles but delivers no frames
        require_min_fw_version( device, rsutils.version( "7.61.47150" ), "device point cloud" )
    stream_type = getattr( rs.stream, stream )
    sensor, profile = perception( device, stream_type )
    frames = Collector()
    check_content( device, profile, frames.wait( stream_type, start( sensor, profile, frames ) ) )
    sensor.stop()
    sensor.start( frames )
    check_content( device, profile, frames.wait( stream_type, time.monotonic() ) )
    stop( sensor )
    stopped = len( frames.of( stream_type ) )
    time.sleep( QUIET_S )
    assert len( frames.of( stream_type ) ) == stopped, "no frames after stop"
    check_content( device, profile, frames.wait( stream_type, start( sensor, profile, frames ) ) )
    stop( sensor )


@pytest.mark.device_exclude( "D555" )
def test_mapping_stream_switch(device):
    """One Mapping sensor switches Point Cloud -> Labeled Point Cloud -> Occupancy -> Point Cloud, each with valid frames."""
    require_min_fw_version( device, rsutils.version( "7.62.0.0" ), "labeled point cloud" )
    frames = Collector()
    for stream_type in ( rs.stream.point_cloud, rs.stream.labeled_point_cloud, rs.stream.occupancy, rs.stream.point_cloud ):
        sensor, profile = perception( device, stream_type )
        check_content( device, profile, frames.wait( stream_type, start( sensor, profile, frames ) ) )
        stop( sensor )


PD, OCC, LPCL, PCL = ( rs.stream.object_detection, rs.stream.occupancy, rs.stream.labeled_point_cloud,
                       rs.stream.point_cloud )
MAPPING = { OCC, LPCL, PCL }
MIN_FW = { LPCL: "7.62.0.0", PCL: "7.61.47150" }   # older FW publishes the profiles but delivers no frames
CAMERA_OWNED = [ { PD, PCL }, { PD, LPCL } ]   # the camera may refuse the second, or serve only one of them
# Two Mapping streams are test_one_mapping_stream_at_a_time
PAIRS = [( a, b ) for a, b in itertools.permutations( ( PD, OCC, LPCL, PCL ), 2 ) if not { a, b } <= MAPPING]


@pytest.mark.device_exclude( "D555" )   # concurrent Perception lifecycle checks are D585-only
@pytest.mark.parametrize( 'first, second', PAIRS, ids=[f"{a}+{b}".replace( 'stream.', '' ) for a, b in PAIRS] )
def test_add_and_close(device, first, second):
    """A stream added to the streaming Perception sensor streams beside the first; each then closes on its own."""
    if { first, second } == { PD, OCC } and is_gmsl( device ):
        pytest.skip( "pytest-gmsl-perception-mux.py covers PD + Occupancy over GMSL" )
    for t in ( first, second ):
        if t in MIN_FW:
            require_min_fw_version( device, rsutils.version( MIN_FW[t] ), str( t ) )
    sensor, a = perception( device, first )
    _, b = perception( device, second )
    if PCL in ( first, second ):
        settle_depth( device )
    frames = Collector()
    frames.wait( first, start( sensor, a, frames ) )
    since = time.monotonic()
    try:
        sensor.open( b )   # joins the streaming sensor without another start()
    except RuntimeError as e:
        assert { first, second } in CAMERA_OWNED, f"adding {second} to {first} was refused: {e}"
        frames.wait( first, time.monotonic() )   # the first keeps streaming
        return
    frames.wait( first, since )
    if { first, second } in CAMERA_OWNED:
        return
    frames.wait( second, since )
    for t in ( first, second ):   # each keeps its own clock
        assert len( { i['host'] for i in frames.of( t ) } ) == 1, f"{t} mixes timestamp domains"
    # FW: closing PD before a Mapping stream leaves the next Depth start without frames
    closed, kept = ( b, a ) if first == PD else ( a, b )
    sensor.close( [closed] )
    stopped = len( frames.of( closed.stream_type() ) )
    frames.wait( kept.stream_type(), time.monotonic() )
    assert len( frames.of( closed.stream_type() ) ) == stopped, f"{closed} streams after its close"
    sensor.close( [kept] )   # the last stream stops and closes the sensor
    assert sensor.get_active_streams() == []
    stopped = len( frames.of( kept.stream_type() ) )
    time.sleep( QUIET_S )
    assert len( frames.of( kept.stream_type() ) ) == stopped, "no frames after the last close"

@pytest.mark.device_exclude( "D555" )
def test_xyzrgb_stream(device):
    """XYZRGB arrives as colored points: organized, 16 bytes a point, colors only on points with depth."""
    sensor, profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f )
    frames = Collector()
    check_content( device, profile, frames.wait( rs.stream.point_cloud, start( sensor, profile, frames ), XYZRGB_FRAMES ) )
    stop( sensor )


@pytest.mark.device_exclude( "D555" )
@pytest.mark.parametrize( 'width', [640, 1280] )
def test_xyzrgb_color_delta_beyond_16_bits(device, width):
    """In 2C at 15 fps Color is captured about 33.3 ms from Depth: the delta is exact, not saturated at 16 bits."""
    if not is_2c( device ):
        pytest.skip( "3C captures Color together with Depth" )
    require_min_fw_version( device, rsutils.version( "7.63.59186.20318" ), "32-bit color sync delta" )
    sensor, profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f, width, 15 )
    frames = Collector()
    clouds = frames.wait( rs.stream.point_cloud, start( sensor, profile, frames ), XYZRGB_FRAMES )
    stop( sensor )
    deltas = [i['color_delta'] for i in clouds if i['colored']]
    assert deltas, "no colored point cloud"
    assert None not in deltas, "a colored cloud has its Color capture delta"
    assert any( abs( d ) > 32767 for d in deltas ), f"Color capture deltas fit in 16 bits: {deltas}"


@pytest.mark.device_exclude( "D555" )
def test_xyzrgb_vertices_and_ply(device, tmp_path):
    """get_vertices() is an x, y, z view over the colored points, and the PLY carries each point's own color."""
    sensor, profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f, 640 )
    cloud = first_frames( sensor, profile, 1 )[0].as_colored_points()
    v = np.asanyarray( cloud.get_colored_vertices() ).view( XYZRGB )
    xyz = np.asanyarray( cloud.get_vertices( 2 ) )
    assert np.shares_memory( xyz, v ), "a view, not a copy"
    assert np.array_equal( xyz, np.stack( [v['x'], v['y'], v['z']], axis=1 ), equal_nan=True )   # NaN invalid points compare equal
    vp = profile.as_video_stream_profile()
    assert np.asanyarray( cloud.get_vertices( 3 ) ).shape == ( vp.height(), vp.width(), 3 )

    path = str( tmp_path / 'cloud.ply' )
    cloud.export_to_ply( path )
    header, body = re.split( rb'end_header\r?\n', open( path, 'rb' ).read(), 1 )   # text-mode header: CRLF on Windows
    assert re.search( rb'property uchar red\r?\nproperty uchar green\r?\nproperty uchar blue', header )
    kept = v[( np.abs( v['x'] ) >= 1e-6 ) | ( np.abs( v['y'] ) >= 1e-6 ) | ( np.abs( v['z'] ) >= 1e-6 )]
    ply = np.frombuffer( body, dtype=[( 'x', '<f4' ), ( 'y', '<f4' ), ( 'z', '<f4' ), ( 'r', 'u1' ), ( 'g', 'u1' ), ( 'b', 'u1' )],
                         count=len( kept ) )   # y and z are flipped in the PLY; faces follow the vertices
    assert np.array_equal( ply['x'], kept['x'] ) and np.array_equal( ply['y'], -kept['y'] ) and np.array_equal( ply['z'], -kept['z'] )
    assert all( np.array_equal( ply[c], kept[c] ) for c in 'rgb' )


@pytest.mark.device_exclude( "D555" )
@pytest.mark.known_issue( "RSDEV-16508", reason="FW sends NaN for invalid points instead of 0,0,0" )
@pytest.mark.parametrize( 'fmt', ['xyz32f', 'xyzrgb32f'] )
def test_pcl_invalid_points_zero(device, fmt):
    """Points without depth are 0,0,0 (the D400 convention), never NaN."""
    require_min_fw_version( device, rsutils.version( MIN_FW[PCL] ), "device point cloud" )
    sensor, profile = perception( device, rs.stream.point_cloud, getattr( rs.format, fmt ), 640 )
    verts = lambda f: np.array( ( f.as_colored_points() if f.is_colored_points() else f.as_points() ).get_vertices( 2 ) )
    xyz = first_frames( sensor, profile, 1, verts )[0]
    assert not np.isnan( xyz ).any(), "invalid points are 0,0,0"
    assert ( xyz[:, 2] == 0 ).any(), "the scene has points without depth"


@pytest.mark.device_exclude( "D555" )
def test_pcl_format_switch(device):
    """XYZ and XYZRGB share 640x480: each start delivers the format it asked for."""
    xyzrgb = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f, 640, height=480 )   # skips on FW without XYZRGB
    xyz = perception( device, rs.stream.point_cloud, rs.format.xyz32f, 640, height=480 )
    frames = Collector()
    for sensor, profile in ( xyz, xyzrgb, xyz ):
        check_content( device, profile, frames.wait( rs.stream.point_cloud, start( sensor, profile, frames ), XYZRGB_FRAMES ) )
        stop( sensor )


@pytest.mark.device_exclude( "D555" )
def test_xyzrgb_geometry(device, request):
    """XYZRGB points sit where XYZ puts them, in the same units. Medians over the points valid in both, so noise or
    someone walking by does not fail it; on failure both clouds are saved as PLY in the test log directory."""
    rgb_sensor, rgb_profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f, 640, height=480 )   # skips on FW without XYZRGB
    xyz_sensor, xyz_profile = perception( device, rs.stream.point_cloud, rs.format.xyz32f, 640, height=480 )
    xyz = first_frames( xyz_sensor, xyz_profile, XYZRGB_FRAMES )[-1].as_points()
    rgb = first_frames( rgb_sensor, rgb_profile, XYZRGB_FRAMES )[-1].as_colored_points()
    a, b = np.asanyarray( xyz.get_vertices( 2 ) ), np.asanyarray( rgb.get_vertices( 2 ) )
    valid = ( a[:, 2] > 0 ) & ( b[:, 2] > 0 )
    offset = np.linalg.norm( np.median( b[valid] - a[valid], axis=0 ) )
    depth = next( p for p in device.first_depth_sensor().get_stream_profiles() if p.stream_type() == rs.stream.depth )
    streams = { p.stream_index(): p for s in device.query_sensors() for p in s.get_stream_profiles() if p.stream_type() == rs.stream.color }
    # a cloud left in a color frame is off by that color's baseline; the widest, since 2C Color 1 shares the depth origin
    limit = max( np.linalg.norm( depth.get_extrinsics_to( p ).translation ) for p in streams.values() ) / 2
    if not offset < limit:   # also when no point is valid in both (NaN)
        base = os.path.join( getattr( request.config, '_test_logdir', os.getcwd() ),
                             f"xyzrgb-geometry-{device.get_info( rs.camera_info.serial_number )}" )
        xyz.export_to_ply( base + "-xyz.ply", rs.video_frame( rs.frame() ) )
        rgb.export_to_ply( base + "-xyzrgb.ply" )
        log.error( f"Saved the clouds: {base}-xyz.ply, {base}-xyzrgb.ply" )
    assert offset < limit, f"median XYZRGB - XYZ offset {offset * 1000:.1f} mm over {valid.sum()} points, limit {limit * 1000:.1f} mm"


@pytest.mark.device_exclude( "D555" )
@pytest.mark.known_issue( "RSDEV-18567", device="Dual RGB", reason="2C XYZRGB colors sampled 2 px off" )
def test_xyzrgb_color_mapping(device, request):
    """Colored XYZRGB points carry the color of their projection, within one pixel, into the Color frame captured
    color_sync_delta before the cloud, at the FW's 640x360 and the XYZRGB rate: the RGB camera in 3C, Color 1 in 2C
    (it shares the depth origin). On failure the cloud and its Color frame are saved in the test log directory."""
    pcl_sensor, pcl_profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f )
    color_sensor = device.first_depth_sensor() if is_2c( device ) else sensor_named( device, 'RGB Camera' )
    color = stereo_profile( device, rs.stream.color, rs.format.rgb8, 640, 360, 15, 1 if is_2c( device ) else None,
                            color_sensor ).as_video_stream_profile()
    images, clouds = [], []
    start( color_sensor, color, lambda f: images.append( ( f.get_timestamp(), f.get_frame_metadata( MD.frame_counter ),
                                                           np.asanyarray( f.get_data() ).copy() ) ) )
    start( pcl_sensor, pcl_profile, lambda f: clouds.append( f ) if len( clouds ) < XYZRGB_FRAMES else None )
    deadline = time.monotonic() + FRAME_TIMEOUT_S
    while len( clouds ) < XYZRGB_FRAMES and time.monotonic() < deadline:
        time.sleep( 0.05 )
    stop( pcl_sensor )
    stop( color_sensor )
    assert images and clouds, f"{len( images )} Color frames, {len( clouds )} clouds"

    # Find the Color frame by timestamp, not by color_frame_counter: the FW reports it one lower than the Color frame_counter
    def color_of(cloud):   # the host timestamps of one capture differ by under 0.5 ms
        stamp = cloud.get_timestamp() - cloud.get_frame_metadata( MD.color_sync_delta ) / 1000
        return next( ( i for i in images if abs( i[0] - stamp ) < 5 ), None )
    paired = [( c, color_of( c ) ) for c in clouds if c.supports_frame_metadata( MD.color_sync_delta )]
    paired = [p for p in paired if p[1]]   # the host may miss a frame
    assert paired, f"no Color frame a cloud was colored from arrived: clouds at {clouds[0].get_timestamp():.1f}.." \
                   f"{clouds[-1].get_timestamp():.1f} ms, Color frames at {images[0][0]:.1f}..{images[-1][0]:.1f} ms"
    intr, ext = color.get_intrinsics(), pcl_profile.get_extrinsics_to( color )
    rotation, translation = np.array( ext.rotation ).reshape( 3, 3 ).T, np.array( ext.translation )   # column-major
    for cloud, ( _, counter, image ) in paired:
        v = np.asanyarray( cloud.as_colored_points().get_colored_vertices() ).view( XYZRGB )
        v = v[v['a'] == 255]
        p = np.stack( [v['x'], v['y'], v['z']], axis=1 ) @ rotation.T + translation
        u = np.round( p[:, 0] / p[:, 2] * intr.fx + intr.ppx ).astype( int )   # the lens distortion is under 0.1 px
        w = np.round( p[:, 1] / p[:, 2] * intr.fy + intr.ppy ).astype( int )
        inside = np.mean( ( u >= -1 ) & ( u <= intr.width ) & ( w >= -1 ) & ( w <= intr.height ) )
        rgb = np.stack( [v['r'], v['g'], v['b']], axis=1 ).astype( int )
        diff = np.min( [np.abs( image[np.clip( w + dy, 0, intr.height - 1 ), np.clip( u + dx, 0, intr.width - 1 )] - rgb ).max( axis=1 )
                        for dy in ( -1, 0, 1 ) for dx in ( -1, 0, 1 )], axis=0 )   # the best match within one pixel
        matched = np.mean( diff <= COLOR_LEVELS )
        if not ( inside > 0.99 and matched > 0.98 ):
            base = os.path.join( getattr( request.config, '_test_logdir', os.getcwd() ),
                                 f"xyzrgb-color-{device.get_info( rs.camera_info.serial_number )}" )
            cloud.as_colored_points().export_to_ply( base + ".ply" )
            cv2.imwrite( f"{base}-color-{counter}.png", cv2.cvtColor( image, cv2.COLOR_RGB2BGR ) )
            log.error( f"Saved the cloud and its Color frame: {base}.ply, {base}-color-{counter}.png" )
        assert inside > 0.99, f"{( 1 - inside ) * 100:.1f}% of the colored points project outside the Color frame"
        assert matched > 0.98, f"{matched * 100:.1f}% of {len( v )} colored points match the Color frame within one pixel"


@pytest.fixture
def occlusion_removal(device):
    """The XYZRGB sensor and profile, with the occlusion removal control restored after the test."""
    sensor, profile = perception( device, rs.stream.point_cloud, rs.format.xyzrgb32f, 640 )
    if not sensor.supports( rs.option.point_cloud_occlusion_removal ):
        assert is_gmsl( device ), "USB FW with XYZRGB has the occlusion removal control"
        pytest.skip( "GMSL FW with XYZRGB but without the occlusion removal control" )
    original = sensor.get_option( rs.option.point_cloud_occlusion_removal )
    yield sensor, profile
    close_sensors( device )   # writable only before streaming, including after a failed test
    sensor.set_option( rs.option.point_cloud_occlusion_removal, original )


def segmented_pcl(dev):
    """The Perception sensor and its 640x360 XYZ profile. Only FW or a driver older than the minimum may lack them: FW
    versions don't follow content, so the control itself is checked first."""
    sensor, _ = perception( dev, PCL )
    if not sensor.supports( rs.option.point_cloud_segmentation ):
        require_min_fw_version( dev, rsutils.version( "7.63.58994" ), "point cloud segmentation" )
        if is_gmsl( dev ):
            require_min_driver_version( dev, rsutils.version( "1.0.9.6" ), "point cloud segmentation" )
        pytest.fail( "This FW and driver should have the Point Cloud Segmentation control" )
    return sensor, next( p for p in sensor.get_stream_profiles() if p.stream_type() == PCL and p.format() == rs.format.xyz32f
                         and p.as_video_stream_profile().height() == 360 )


@pytest.fixture
def mapping_option(device, option):
    """The Mapping control's value before the test, restored after it."""
    sensor, _ = perception( device, PD )
    if option == rs.option.point_cloud_segmentation:
        segmented_pcl( device )
    if not sensor.supports( option ):
        pytest.skip( "No such control on this camera or transport" )
    original = sensor.get_option( option )
    yield original
    close_sensors( device )   # writable only before streaming, including after a failed test
    sensor.set_option( option, original )


@pytest.mark.device_exclude( "D555" )
def test_pcl_occlusion_removal(device, occlusion_removal):
    """The XYZRGB occlusion removal control is set before streaming, and the frames report the value set."""
    sensor, profile = occlusion_removal
    frames = Collector()
    for value in ( 0, 1 ):
        sensor.set_option( rs.option.point_cloud_occlusion_removal, value )
        assert sensor.get_option( rs.option.point_cloud_occlusion_removal ) == value
        got = frames.wait( rs.stream.point_cloud, start( sensor, profile, frames ), XYZRGB_FRAMES )
        check_content( device, profile, got )
        assert all( i['occlusion'] == value for i in got )
        with pytest.raises( RuntimeError, match="Not settable" ):
            sensor.set_option( rs.option.point_cloud_occlusion_removal, 1 - value )
        stop( sensor )


@pytest.fixture
def pcl_segmentation(device):
    """The Perception sensor and its 640x360 XYZ profile, with the segmentation control restored after the test."""
    sensor, profile = segmented_pcl( device )
    original = sensor.get_option( rs.option.point_cloud_segmentation )
    yield sensor, profile
    close_sensors( device )   # writable only before streaming, including after a failed test
    sensor.set_option( rs.option.point_cloud_segmentation, original )


@pytest.mark.device_exclude( "D555" )
@SEGMENTATION_FAILS
def test_pcl_segmentation(device, pcl_segmentation):
    """The 640x360 XYZ cloud streams with the segmentation Off and On, and its frames tell which. Over USB it shares the
    LPCL transport, so each start next to an LPCL one delivers the stream it asked for."""
    sensor, profile = pcl_segmentation
    _, lpcl = perception( device, LPCL )
    frames = Collector()
    for value in ( 0, 1, 0 ):
        sensor.set_option( rs.option.point_cloud_segmentation, value )
        assert sensor.get_option( rs.option.point_cloud_segmentation ) == value
        got = frames.wait( PCL, start( sensor, profile, frames ) )
        check_content( device, profile, got )
        with pytest.raises( RuntimeError, match="Not settable" ):
            sensor.set_option( rs.option.point_cloud_segmentation, 1 - value )
        stop( sensor )
        for mode, classes in ( i['segmentation'] for i in got ):
            assert ( mode and classes == 1 ) if value else not mode, f"segmentation {value}: mode {mode}, classes {classes}"
        check_content( device, lpcl, frames.wait( LPCL, start( sensor, lpcl, frames ) ) )
        stop( sensor )


@pytest.mark.device_exclude( "D555" )
@SEGMENTATION_FAILS
def test_pcl_segmentation_refused_while_depth_streams(device, pcl_segmentation):
    """The camera refuses the segmented cloud next to a running Depth, which keeps streaming; it starts once Depth stops."""
    sensor, profile = pcl_segmentation
    sensor.set_option( rs.option.point_cloud_segmentation, 1 )
    stereo, frames = device.first_depth_sensor(), Collector()
    frames.wait( rs.stream.depth, start( stereo, depth( device, 640, 360 ), frames ) )
    with pytest.raises( RuntimeError ):
        start( sensor, profile, frames )   # refused by either open() or start()
    frames.wait( rs.stream.depth, time.monotonic() )
    close_sensors( device )
    frames.wait( PCL, start( sensor, profile, frames ) )
    stop( sensor )


def sensor_named(dev, name):
    return next( s for s in dev.query_sensors() if s.get_info( rs.camera_info.name ) == name )


@pytest.mark.device_exclude( "D555" )
@pytest.mark.parametrize( 'fmt, height', [( 'xyz32f', 480 ), ( 'xyz32f', 360 ), ( 'xyzrgb32f', 480 )] )
def test_pcl_record_playback(device, tmp_path, fmt, height):
    """A recorded device point cloud plays back byte for byte, in its own frame class."""
    require_min_fw_version( device, rsutils.version( "7.61.47150" ), "device point cloud" )
    sensor, profile = segmented_pcl( device ) if height == 360 else \
        perception( device, rs.stream.point_cloud, getattr( rs.format, fmt ), 640, height=height )
    name, path = sensor.get_info( rs.camera_info.name ), str( tmp_path / 'pcl.db3' )
    kind = lambda f: 'colored_points' if f.is_colored_points() else 'points' if f.is_points() else 'frame'
    recorder = rs.recorder( path, device )
    recorded = first_frames( sensor_named( recorder, name ), profile, XYZRGB_FRAMES, lambda f: bytes( f.get_data() ) )
    recorder = None   # closes the file

    player = rs.context().load_device( path )
    player.as_playback().set_real_time( False )
    play_sensor = sensor_named( player, name )
    played = first_frames( play_sensor, play_sensor.get_stream_profiles()[0], XYZRGB_FRAMES,
                           lambda f: ( kind( f ), bytes( f.get_data() ) ) )
    expected = 'colored_points' if fmt == 'xyzrgb32f' else 'points'
    assert played == [( expected, data ) for data in recorded]


def test_enable_all_streams_leaves_out_custom_nn(device):
    """Custom NN can't stream with Object Detection, so only an explicit request opens it."""
    cfg = rs.config()
    cfg.enable_device( device.get_info( rs.camera_info.serial_number ) )
    cfg.enable_all_streams()
    try:
        streams = [s.stream_type() for s in cfg.resolve( rs.pipeline_wrapper( rs.pipeline() ) ).get_streams()]
    except RuntimeError as e:   # the camera may refuse other combinations; never over Custom NN
        assert 'Custom NN' not in str( e )
        return
    assert rs.stream.custom_nn not in streams


@pytest.mark.device_exclude( "D555" )   # Custom NN is D585-only
def test_pipeline_starts_color_before_custom_nn(device):
    """The pipeline opens Color before Custom NN, so a Color profile the camera refuses once Custom NN runs works."""
    perception( device, rs.stream.custom_nn )   # skips when slot 2 holds no model
    cfg = rs.config()
    cfg.enable_device( device.get_info( rs.camera_info.serial_number ) )
    cfg.enable_stream( rs.stream.custom_nn, rs.format.y8, 30 )
    cfg.enable_stream( rs.stream.color, 640, 480, rs.format.rgb8, 30 )
    pipe = rs.pipeline()
    pipe.start( cfg )
    try:
        streams = set()
        for _ in range( 60 ):
            streams |= { f.get_profile().stream_type() for f in pipe.wait_for_frames() }
        assert streams == { rs.stream.custom_nn, rs.stream.color }
    finally:
        pipe.stop()


def test_one_mapping_stream_at_a_time(device):
    """Two Mapping streams are an SDK refusal, together or added to a running one, which keeps streaming."""
    require_min_fw_version( device, rsutils.version( MIN_FW[LPCL] ), "labeled point cloud" )
    sensor, occ = perception( device, OCC )
    _, lpcl = perception( device, LPCL )
    message = "one of Point Cloud, Labeled Point Cloud, Occupancy, or Segmentation at a time"
    frames = Collector()
    assert rejected( sensor, [occ, lpcl], frames, match=message )
    frames.wait( OCC, start( sensor, occ, frames ) )
    with pytest.raises( RuntimeError, match=message ):
        sensor.open( lpcl )
    frames.wait( OCC, time.monotonic() )
    stop( sensor )


# Both start orders must accept every native source, with either segmentation state.
DEPTH_SOURCES = [( 640, 360, 30 ), ( 1280, 720, 30 ), ( 848, 480, 30 ),
                 ( 640, 480, 30 ), ( 1280, 960, 30 ), ( 480, 270, 30 ), ( 424, 240, 30 )]


MAPPINGS = { 'occupancy-seg-off': ( 'occupancy', 0 ), 'occupancy-seg-on': ( 'occupancy', 1 ),
             'lpcl-seg-off': ( 'labeled_point_cloud', 0 ), 'lpcl-seg-on': ( 'labeled_point_cloud', 1 ) }


@pytest.fixture(params=[pytest.param( m, id=name, marks=SEGMENTATION_FAILS if m[1] else () )
                        for name, m in MAPPINGS.items()])
def mapping(device, request):
    require_min_fw_version( device, rsutils.version("7.61.47181"), "Mapping graph rebuild" )
    stream, segmented = request.param
    sensor, profile = perception( device, getattr( rs.stream, stream ) )
    option = rs.option.occupancy_grid_segmentation if stream == 'occupancy' else rs.option.labeled_point_cloud_segmentation
    original = sensor.get_option( option ) if sensor.supports( option ) else None
    if original is None and (stream == 'labeled_point_cloud' or segmented):
        pytest.skip( "No Mapping segmentation control" )
    try:
        if original is not None:
            sensor.set_option( option, segmented )
        settle_depth( device )
        yield sensor, profile
    finally:
        # These controls are writable only before streaming, including after a failed test.
        close_sensors( device )
        if original is not None:
            sensor.set_option( option, original )


SEGMENTED_NOT_READY = pytest.mark.known_issue( "RSDEV-17887", device_type="GMSL", fw_below="7.63.58822",
                                               reason="segmented Mapping stays not ready while Depth streams" )
# Not run: these sessions can kill the host USB controller, taking every camera on the bench down
SEGMENTED_KILLS_USB = pytest.mark.known_issue( "RSDEV-18570", device="Dual RGB", device_type="USB", run=False,
                                               reason="segmented Occupancy/LPCL with Depth other than 640x360 can kill the host USB controller" )


def mapping_with_depth(*segmented_marks):
    """Every Mapping with every Depth source, with the given marks on the segmented ones"""
    return pytest.mark.parametrize( 'mapping, source', [pytest.param( m, s, id=f"{name}-{s[0]}x{s[1]}",
        marks=[*segmented_marks, *( [SEGMENTED_KILLS_USB] if s[:2] != ( 640, 360 ) else [] ),
               SEGMENTATION_FAILS] if m[1] else () )
        for ( name, m ), s in itertools.product( MAPPINGS.items(), DEPTH_SOURCES )], indirect=['mapping'] )


@mapping_with_depth( SEGMENTED_NOT_READY )
def test_occ_after_depth(device, mapping, source):
    """With Depth running, Occupancy/LPCL starts with any native size at its frame rate."""
    occ, occ_profile = mapping
    stream_type = occ_profile.stream_type()
    stereo, frames = device.first_depth_sensor(), Collector()
    frames.wait( rs.stream.depth, start( stereo, [depth( device, *source )], frames ) )
    since = start( occ, occ_profile, frames )
    frames.wait( stream_type, since )
    frames.wait( rs.stream.depth, since )
    check_depth_reference( device, frames.of( stream_type, since ), public=True )
    stop( occ )
    frames.wait( rs.stream.depth, time.monotonic(), MIN_FRAMES[rs.stream.depth] // 2 )   # Depth unaffected
    stop( stereo )


@mapping_with_depth()
def test_depth_joins_occ(device, mapping, source):
    """Native Depth can join either Mapping stream at the same rate."""
    occ, occ_profile = mapping
    stream_type = occ_profile.stream_type()
    stereo, frames = device.first_depth_sensor(), Collector()
    frames.wait( stream_type, start( occ, occ_profile, frames ) )
    since = start( stereo, [depth( device, *source )], frames )
    frames.wait( rs.stream.depth, since )
    frames.wait( stream_type, since )
    check_depth_reference( device, frames.of( stream_type, since ), public=True )
    stop( stereo )   # Mapping keeps its own Depth source
    frames.wait( stream_type, time.monotonic() )
    stop( occ )


def ir_join_case(name, indices, source):
    """Marks the segmented cases off 640x360, and where a stream sometimes stops: LPCL at 1280x720, and in 2C also Occupancy with one IR."""
    marks, reason = [], "a stream sometimes stops when Depth + IR join Mapping"
    if MAPPINGS[name][1] and source != ( 640, 360 ):
        marks.append( SEGMENTED_KILLS_USB )   # first: the first matching known_issue wins
    if name.startswith( 'lpcl' ) and source == ( 1280, 720 ):
        marks.append( pytest.mark.known_issue( "RSDEV-17167", reason=reason ) )
    elif name == 'occupancy-seg-off' and len( indices ) == 1:
        marks.append( pytest.mark.known_issue( "RSDEV-17167", device="Dual RGB", reason=reason ) )
    if MAPPINGS[name][1]:
        marks.append( SEGMENTATION_FAILS )   # last, so the marks above win
    irs = '+'.join( f"ir{i}" for i in indices )
    return pytest.param( MAPPINGS[name], indices, source, marks=marks, id=f"{name}-{irs}-{source[0]}x{source[1]}" )


@pytest.mark.device_exclude( "D555" )
@pytest.mark.device_type_exclude( "GMSL" )
@pytest.mark.parametrize( 'mapping, indices, source', [ir_join_case( *case ) for case in itertools.product(
    MAPPINGS, [( 1, ), ( 2, ), ( 1, 2 )], [( 640, 360 ), ( 1280, 720 )] )], indirect=['mapping'] )
def test_depth_and_ir_join_mapping(device, mapping, source, indices):
    """D585 USB can add matching stereo profiles while Mapping is already delivering frames."""
    occ, occ_profile = mapping
    stream_type = occ_profile.stream_type()
    stereo, frames = device.first_depth_sensor(), Collector()
    requests = [depth( device, *source )] + [
        stereo_profile( device, rs.stream.infrared, rs.format.y8, *source, index=i ) for i in indices
    ]
    frames.wait( stream_type, start( occ, occ_profile, frames ) )
    since = start( stereo, requests, frames )
    frames.wait( rs.stream.depth, since )
    frames.wait( stream_type, since )
    for i in indices:
        frames.wait( rs.stream.infrared, since, index=i )
    stop( stereo )
    frames.wait( stream_type, time.monotonic() )
    stop( occ )


def test_colors_and_occ_2c(device, mapping):
    """Join Mapping twice. Both colors must recover and Mapping must survive each close."""
    if not is_2c( device ):
        pytest.skip( "3C colors stream from their own sensor" )
    occ, occ_profile = mapping
    stream_type = occ_profile.stream_type()
    stereo, frames = device.first_depth_sensor(), Collector()
    fps = occ_profile.fps()
    rgb = colors( device, fps )
    frames.wait( stream_type, start( occ, occ_profile, frames ) )
    for requests in ( rgb, [depth( device, 640, 360, fps )] + rgb ):
        since = start( stereo, requests, frames )
        for profile in requests:
            frames.wait( profile.stream_type(), since, index=profile.stream_index() )
        frames.wait( stream_type, since )
        stop( stereo )
        frames.wait( stream_type, time.monotonic() )
    stop( occ )


@pytest.mark.parametrize( 'mapping', [pytest.param( m, id=name, marks=[SEGMENTED_NOT_READY, SEGMENTATION_FAILS] if m[1] else () )
                                      for name, m in MAPPINGS.items()], indirect=True )
def test_depth_and_colors_then_occ_2c(device, mapping):
    """Check both color pins while Mapping runs, after it closes and after reopening Stereo."""
    if not is_2c( device ):
        pytest.skip( "3C colors stream from their own sensor" )
    occ, occ_profile = mapping
    stereo, frames = device.first_depth_sensor(), Collector()
    fps = occ_profile.fps()
    rgb = colors( device, fps )

    def wait_colors(since):
        for i in ( 1, 2 ):
            frames.wait( rs.stream.color, since, index=i )

    wait_colors( start( stereo, [depth( device, 640, 360, fps )] + rgb, frames ) )
    since = start( occ, occ_profile, frames )
    frames.wait( occ_profile.stream_type(), since )
    frames.wait( rs.stream.depth, since )
    wait_colors( since )
    stop( occ )
    wait_colors( time.monotonic() )
    stop( stereo )
    wait_colors( start( stereo, rgb, frames ) )
    stop( stereo )


@pytest.mark.device_type_exclude( "GMSL" )
def test_left_mjpeg_with_mapping_2c(device, mapping):
    """Exercise rapid stop and reopen as the camera rebuilds its left Color producer."""
    if not is_2c( device ):
        pytest.skip( "3C colors stream from their own sensor" )
    _, profile = mapping
    occ, member = perception( device, profile.stream_type(), fps=30 )
    stereo = device.first_depth_sensor()
    left = stereo_profile( device, rs.stream.color, rs.format.mjpeg, 640, 360, index=1 )
    for mapping_first in ( False, True ):
        first, second = ( stereo, left ), ( occ, member )
        if mapping_first:
            first, second = second, first
        frames = Collector()
        frames.wait( first[1].stream_type(), start( first[0], first[1], frames ) )
        since = start( second[0], second[1], frames )
        frames.wait( rs.stream.color, since, index=1 )
        frames.wait( member.stream_type(), since )
        stop( second[0] )
        frames.wait( first[1].stream_type(), time.monotonic() )
        stop( first[0] )


def test_od_refused_with_rectification(device):
    """Object Detection is an SDK refusal while dual RGB rectification is on."""
    stereo = device.first_depth_sensor()
    if not stereo.supports( rs.option.dual_rgb_rectification ):
        pytest.skip( "No dual RGB rectification" )
    sensor, od_profile = perception( device, rs.stream.object_detection )
    original = stereo.get_option( rs.option.dual_rgb_rectification )
    stereo.set_option( rs.option.dual_rgb_rectification, 1 )
    try:
        assert rejected( sensor, od_profile, Collector(), match="Object detection is not supported while dual RGB rectification is on" )
    finally:
        stereo.set_option( rs.option.dual_rgb_rectification, original )


PERCEPTION_OPTIONS = { rs.option.object_detection_distance: ( 'Object Detection Distance', PD ),
                       rs.option.occupancy_grid_segmentation: ( 'Occupancy Grid Segmentation', OCC ),
                       rs.option.labeled_point_cloud_segmentation: ( 'Labeled Point Cloud Segmentation', LPCL ),
                       rs.option.point_cloud_occlusion_removal: ( 'Point Cloud Occlusion Removal', PCL ),
                       rs.option.point_cloud_segmentation: ( 'Point Cloud Segmentation', PCL ),
                       rs.option.global_time_enabled: ( 'Global Time Enabled', rs.stream.any ) }


@pytest.mark.device_exclude( "D555" )
def test_option_owner_streams(device):
    """A stream-owned control gives its stream; a sensor-level one gives stream.any."""
    require_min_fw_version( device, rsutils.version( "7.58.40802.12738" ), "Object Detection Distance" )
    sensor, _ = perception( device, PD )
    supported = [o for o in PERCEPTION_OPTIONS if sensor.supports( o )]
    assert rs.option.global_time_enabled in supported
    assert rs.option.object_detection_distance in supported
    for option in supported:
        name, stream = PERCEPTION_OPTIONS[option]
        assert str( option ) == name
        assert sensor.get_option_stream( option ) == stream, name


@pytest.mark.device_exclude( "D555" )
@pytest.mark.parametrize( 'option', [rs.option.occupancy_grid_segmentation, rs.option.labeled_point_cloud_segmentation,
                                     rs.option.point_cloud_occlusion_removal, rs.option.point_cloud_segmentation],
                          ids=['occupancy', 'lpcl', 'point_cloud', 'point_cloud_segmentation'] )
@pytest.mark.parametrize( 'stream', [OCC, LPCL, PCL], ids=['occupancy', 'lpcl', 'point_cloud'] )
def test_mapping_option_writable_unless_a_mapping_stream_streams(device, option, stream, mapping_option):
    """A Mapping control takes a value while only Object Detection streams, and refuses one while a Mapping stream streams."""
    if stream in MIN_FW:
        require_min_fw_version( device, rsutils.version( MIN_FW[stream] ), str( stream ) )
    sensor, od = perception( device, PD )
    _, mapping = perception( device, stream )
    original = mapping_option
    frames = Collector()
    frames.wait( PD, start( sensor, od, frames ) )
    sensor.set_option( option, 1 - original )
    assert sensor.get_option( option ) == 1 - original
    sensor.set_option( option, original )   # the Mapping stream below starts from the original value
    stop( sensor )
    frames.wait( stream, start( sensor, mapping, frames ) )
    with pytest.raises( RuntimeError, match="Mapping stream" ):
        sensor.set_option( option, original )
    stop( sensor )
