# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# The raw Color 1 / Color 2 are the two stereo imagers themselves, and Infrared 1 / 2 are the same imagers rectified
# by the ASIC. So rectifying a raw color eye into its IR's geometry with the SDK's calibration (the color
# intrinsics and its extrinsics to that IR) must put every feature on the IR's pixel. This is the calibration the
# dual-RGB rectification filter runs on; a wrong one leaves pixels of row offset between the eyes.
# The filter itself rectifies into the firmware's rectified camera (the IR's Krect), so its output must land on
# the IR of the same imager too, with the IR's intrinsics.
# Needs a static scene with some texture, which the camera sees in both IR and color.

import time

import cv2
import numpy as np
import pytest
import pyrealsense2 as rs
import d401_helper as helper
from d401_helper import COLOR1, COLOR2, IR1, IR2

pytestmark = [pytest.mark.device_each( "D401", "D405" )]

FRAMES = 10         # averaged per stream, against sensor noise
WARMUP = 30         # frames dropped while exposure settles
MAX_MEDIAN_PX = 0.3
MAX_P90_PX = 0.75
MIN_TILES = 30


@pytest.fixture( scope="module", autouse=True )
def require_dual_rgb( test_device ):
    dev, _ = test_device
    helper.skip_without_color2( dev )


@pytest.fixture
def depth_sensor( test_device ):
    dev, _ = test_device
    sensor = dev.first_depth_sensor()
    # The projector pattern is in the IR only; keep it out of the comparison
    emitter = sensor.get_option( rs.option.emitter_enabled ) if sensor.supports( rs.option.emitter_enabled ) else None
    if emitter is not None:
        sensor.set_option( rs.option.emitter_enabled, 0 )
    yield sensor
    if emitter is not None:
        sensor.set_option( rs.option.emitter_enabled, emitter )


def average_frames( sensor, profiles, block=None, out_profiles=None ):
    """{stream index: the mean image of FRAMES frames} for each profile, after WARMUP frames. With a processing
    block, of its output, and the output profile of each stream index is put in out_profiles."""
    q = rs.frame_queue( 64, keep_frames=True )
    sensor.open( profiles )
    images = { p.stream_index(): [] for p in profiles }
    try:
        sensor.start( q )
        try:
            seen = 0
            deadline = time.time() + 30
            while min( len( v ) for v in images.values() ) < FRAMES and time.time() < deadline:
                ok, f = q.try_wait_for_frame( 5000 )
                if not ok:
                    break
                seen += 1
                if block:
                    f = block.process( f )
                i = f.get_profile().stream_index()
                if out_profiles is not None:
                    out_profiles[i] = f.get_profile()
                if seen > WARMUP * len( profiles ) and len( images[i] ) < FRAMES:
                    images[i].append( np.asanyarray( f.get_data() ).astype( np.float32 ) )
        finally:
            sensor.stop()
    finally:
        sensor.close()
    for i, v in images.items():
        assert v, f"No frames from stream index {i}"
    return { i: np.mean( v, axis=0 ) for i, v in images.items() }


def project( intr, x, y ):
    """rs2_project_point_to_pixel for normalized rays (x, y, 1), vectorized."""
    c = intr.coeffs
    if intr.model in ( rs.distortion.brown_conrady, rs.distortion.modified_brown_conrady,
                       rs.distortion.inverse_brown_conrady ):
        r2 = x * x + y * y
        f = 1 + c[0] * r2 + c[1] * r2 * r2 + c[4] * r2 * r2 * r2
        if intr.model == rs.distortion.brown_conrady:
            dx = x * f + 2 * c[2] * x * y + c[3] * ( r2 + 2 * x * x )
            dy = y * f + 2 * c[3] * x * y + c[2] * ( r2 + 2 * y * y )
        else:
            x, y = x * f, y * f
            dx = x + 2 * c[2] * x * y + c[3] * ( r2 + 2 * x * x )
            dy = y + 2 * c[3] * x * y + c[2] * ( r2 + 2 * y * y )
        x, y = dx, dy
    else:
        assert intr.model == rs.distortion.none, f"Unexpected color distortion model {intr.model}"
    return x * intr.fx + intr.ppx, y * intr.fy + intr.ppy


def color_in_ir_geometry( color_image, color_profile, ir_profile ):
    """The raw color image resampled onto the IR's pixel grid, using only the SDK's calibration."""
    ir = ir_profile.as_video_stream_profile().get_intrinsics()
    col = color_profile.as_video_stream_profile().get_intrinsics()
    ext = ir_profile.get_extrinsics_to( color_profile )
    R = np.array( ext.rotation, np.float64 ).reshape( 3, 3 ).T   # column-major -> row-major
    u, v = np.meshgrid( np.arange( ir.width, dtype=np.float64 ), np.arange( ir.height, dtype=np.float64 ) )
    rays = np.stack( [( u - ir.ppx ) / ir.fx, ( v - ir.ppy ) / ir.fy, np.ones_like( u )], -1 ) @ R.T
    sx, sy = project( col, rays[..., 0] / rays[..., 2], rays[..., 1] / rays[..., 2] )
    sx, sy = sx.astype( np.float32 ), sy.astype( np.float32 )
    gray = cv2.cvtColor( np.clip( color_image, 0, 255 ).astype( np.uint8 ), cv2.COLOR_RGB2GRAY ).astype( np.float32 )
    valid = ( sx >= 0 ) & ( sy >= 0 ) & ( sx <= col.width - 1 ) & ( sy <= col.height - 1 )
    return cv2.remap( gray, sx, sy, cv2.INTER_LINEAR ), valid


def tile_shifts( a, b, valid, tile=64, step=32 ):
    """(dx, dy) of b relative to a, per textured tile, by phase correlation."""
    def band( g ):   # the color and IR differ in brightness and spectrum: compare edges only
        g = cv2.GaussianBlur( g, ( 0, 0 ), 1.0 )
        return g - cv2.GaussianBlur( g, ( 0, 0 ), 12 )
    A, B = band( a ), band( b )
    win = cv2.createHanningWindow( ( tile, tile ), cv2.CV_32F )
    out = []
    for y in range( 0, A.shape[0] - tile + 1, step ):
        for x in range( 0, A.shape[1] - tile + 1, step ):
            if not valid[y:y + tile, x:x + tile].all():
                continue
            pa, pb = A[y:y + tile, x:x + tile], B[y:y + tile, x:x + tile]
            if pa.std() < 2 or pb.std() < 2:
                continue
            ( dx, dy ), response = cv2.phaseCorrelate( pa, pb, win )
            if response >= 0.25:
                out.append( ( dx, dy ) )
    return np.array( out ).reshape( -1, 2 )


def check_eyes_match_ir( sensor, w, h ):
    ir = [helper.require_profile( sensor, key, rs.format.y8, w, h ) for key in ( IR1, IR2 )]
    color = [helper.require_profile( sensor, key, rs.format.rgb8, w, h ) for key in ( COLOR1, COLOR2 )]
    ir_images = average_frames( sensor, ir )
    time.sleep( 2 )   # D400 FW wants a sensor closed a moment before it opens again
    color_images = average_frames( sensor, color )
    failures = []
    for ir_p, color_p in zip( ir, color ):
        resampled, valid = color_in_ir_geometry( color_images[color_p.stream_index()], color_p, ir_p )
        shifts = tile_shifts( ir_images[ir_p.stream_index()], resampled, valid )
        if len( shifts ) < MIN_TILES:
            pytest.skip( f"Scene too plain to compare: {len( shifts )} matching tiles in Color {color_p.stream_index()}" )
        median = np.median( shifts, axis=0 )
        p90 = np.percentile( np.abs( shifts ), 90, axis=0 )
        msg = ( f"Color {color_p.stream_index()} vs Infrared {ir_p.stream_index()} at {w}x{h}: {len( shifts )} tiles, "
                f"median dx {median[0]:+.2f} dy {median[1]:+.2f} px, p90 |dx| {p90[0]:.2f} |dy| {p90[1]:.2f} px" )
        print( msg )
        if np.abs( median ).max() > MAX_MEDIAN_PX or p90.max() > MAX_P90_PX:
            failures.append( msg )
    assert not failures, "Raw color calibration does not match the IR of the same imager:\n" + "\n".join( failures )


def rectification_filter( sensor ):
    for f in sensor.get_recommended_filters():
        if f.get_info( rs.camera_info.name ) == "RGB Rectification":
            return f
    pytest.skip( "No RGB Rectification filter on this sensor" )


def check_filter_matches_ir( sensor, w, h ):
    block = rectification_filter( sensor )
    ir = [helper.require_profile( sensor, key, rs.format.y8, w, h ) for key in ( IR1, IR2 )]
    color = [helper.require_profile( sensor, key, rs.format.rgb8, w, h ) for key in ( COLOR1, COLOR2 )]
    ir_images = average_frames( sensor, ir )
    time.sleep( 2 )   # D400 FW wants a sensor closed a moment before it opens again
    out_profiles = {}
    rectified = average_frames( sensor, color, block, out_profiles )
    failures = []
    for ir_p, color_p in zip( ir, color ):
        i = color_p.stream_index()
        # The output advertises the IR's camera, without distortion
        k = out_profiles[i].as_video_stream_profile().get_intrinsics()
        ir_k = ir_p.as_video_stream_profile().get_intrinsics()
        assert k.model == rs.distortion.none
        assert ( k.fx, k.fy, k.ppx, k.ppy ) == pytest.approx( ( ir_k.fx, ir_k.fy, ir_k.ppx, ir_k.ppy ), abs=1e-3 ), \
            f"Rectified Color {i} intrinsics are not the IR Krect at {w}x{h}"
        gray = cv2.cvtColor( np.clip( rectified[i], 0, 255 ).astype( np.uint8 ), cv2.COLOR_RGB2GRAY )
        valid = cv2.erode( ( gray > 0 ).astype( np.uint8 ), np.ones( ( 5, 5 ), np.uint8 ) ) > 0   # no black border
        shifts = tile_shifts( ir_images[ir_p.stream_index()], gray.astype( np.float32 ), valid )
        if len( shifts ) < MIN_TILES:
            pytest.skip( f"Scene too plain to compare: {len( shifts )} matching tiles in Color {i}" )
        median = np.median( shifts, axis=0 )
        p90 = np.percentile( np.abs( shifts ), 90, axis=0 )
        msg = ( f"Rectified Color {i} vs Infrared {ir_p.stream_index()} at {w}x{h}: {len( shifts )} tiles, "
                f"median dx {median[0]:+.2f} dy {median[1]:+.2f} px, p90 |dx| {p90[0]:.2f} |dy| {p90[1]:.2f} px" )
        print( msg )
        if np.abs( median ).max() > MAX_MEDIAN_PX or p90.max() > MAX_P90_PX:
            failures.append( msg )
    assert not failures, "The rectification filter output does not land on the IR:\n" + "\n".join( failures )


@pytest.mark.context( "nightly" )
def test_raw_eyes_match_ir( depth_sensor ):
    check_eyes_match_ir( depth_sensor, 640, 480 )


@pytest.mark.context( "weekly" )
@pytest.mark.parametrize( "w,h", [( 1280, 720 ), ( 848, 480 )] )
def test_raw_eyes_match_ir_other_resolutions( depth_sensor, w, h ):
    check_eyes_match_ir( depth_sensor, w, h )


@pytest.mark.context( "nightly" )
def test_rectified_eyes_match_ir( depth_sensor ):
    check_filter_matches_ir( depth_sensor, 640, 480 )


@pytest.mark.context( "weekly" )
@pytest.mark.parametrize( "w,h", [( 1280, 720 ), ( 848, 480 )] )
def test_rectified_eyes_match_ir_other_resolutions( depth_sensor, w, h ):
    check_filter_matches_ir( depth_sensor, w, h )
