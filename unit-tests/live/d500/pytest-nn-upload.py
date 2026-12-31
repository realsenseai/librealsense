# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# NN model upload (nn_loader), on the D585 over USB and GMSL: reported (and not on the D535), the stored model's info,
# the checks done before any transfer, and the device rejecting a bad package.
# Uploads of a real model package (then detecting with it) need a valid model package and are not covered yet.

import pytest
import pyrealsense2 as rs
import pyrsutils as rsutils
import time
import json
import struct
import zlib
from rspy.pytest.device_helpers import require_min_fw_version, is_d585_on_gmsl
import logging
log = logging.getLogger(__name__)


# Each test picks its cameras: device_each markers add up, so a module-level one could not be narrowed per test
pytestmark = [
    pytest.mark.device_exclude( "D585S" ),       # the safety SKU has no perception sensor
    pytest.mark.device_type_exclude( "DDS" ),
]
nn_upload_cameras = pytest.mark.device_each( "D585" )   # LibCI has no D555 on USB: its D555s run over DDS, excluded above

NN_UPLOAD_MIN_FW = rsutils.version( 7, 61, 0, 0 )   # as in d500-nn-loader.cpp
NN_GMSL_MIN_FW = rsutils.version( 7, 63, 59017, 20255 )   # older GMSL FW refuses NN packages and has no NN_INFO
NN_INFO_MIN_FW = rsutils.version( 7, 63, 0, 0 )     # the model description table; every 7.63 build has it over USB
MAX_FILE_SIZE = ( 1 << 16 ) * 1000 - 16
GARBAGE = bytes( range( 256 ) ) * 16                 # not a package: no package magic


def require_gmsl_nn_fw( dev ):
    if is_d585_on_gmsl( dev ):
        require_min_fw_version( dev, NN_GMSL_MIN_FW, "NN tables over GMSL" )


# HKR package header: magic, format version, header size, flags, entry count, package type, total size, header CRC
HKRP_HEADER = struct.Struct( "<4sHHIHHII" )
HKRP_FORMAT_1_0 = 0x0100
HKRP_TYPE_NN = 1
HKRP_ENTRY_SIZE = 24


def unsigned_header():
    """An unsigned package header with one empty entry: valid up to the FW's signature check, refused after it"""
    size = HKRP_HEADER.size + HKRP_ENTRY_SIZE
    entry = bytes( HKRP_ENTRY_SIZE )
    pack = lambda crc: HKRP_HEADER.pack( b"HKRP", HKRP_FORMAT_1_0, size, 0, 1, HKRP_TYPE_NN, size, crc ) + entry
    return pack( zlib.crc32( pack( 0 ) ) )   # the CRC is computed with its own field zeroed


UNSIGNED_HEADER = unsigned_header()


def is_locked( dev ):
    return dev.get_info( rs.camera_info.camera_locked ) == "YES"


@pytest.fixture
def loader( test_device ):
    dev, _ = test_device
    require_min_fw_version( dev, NN_UPLOAD_MIN_FW, "NN upload" )
    assert dev.is_nn_loader()
    return dev.as_nn_loader()


@pytest.fixture
def perception( test_device ):
    dev, _ = test_device
    try:
        sensor = dev.first_perception_sensor()   # throws if the device has no perception sensor
    except RuntimeError:
        pytest.skip( "Device has no perception sensor" )
    profile = next( ( p for p in sensor.get_stream_profiles() if p.stream_type() == rs.stream.object_detection ), None )
    if profile is None:
        pytest.skip( "Perception sensor has no object-detection profile" )
    yield sensor, profile
    for close in ( sensor.stop, sensor.close ):   # never hand the next test an open sensor
        try:
            close()
        except RuntimeError:
            pass                                 # not started/open, the normal path


def frames_for( sensor, profile, seconds, action=None ):
    """Streams detections for the given time, running the action in the middle; returns the frame count."""
    frames = []
    sensor.open( profile )
    sensor.start( frames.append )
    try:
        time.sleep( seconds / 2 )
        if action:
            action()
        time.sleep( seconds / 2 )
    finally:
        sensor.stop()
        sensor.close()
    return len( frames )


@nn_upload_cameras
def test_reported( test_device ):
    dev, _ = test_device
    assert dev.is_nn_loader()


@pytest.mark.device_each( "D535" )   # shares the D585's device classes and FW, without the NN upload
def test_not_reported_on_d535( test_device ):
    dev, _ = test_device
    assert not dev.is_nn_loader()


@nn_upload_cameras
def test_old_firmware_refused( test_device ):
    dev, _ = test_device
    if rsutils.version( dev.get_info( rs.camera_info.firmware_version ) ) >= NN_UPLOAD_MIN_FW:
        pytest.skip( "Needs a D585 with FW older than the NN upload" )
    loader = dev.as_nn_loader()
    supported, reason = loader.is_upload_supported()
    assert not supported and "not supported by this camera's firmware" in reason
    with pytest.raises( RuntimeError, match="not supported by this camera's firmware" ):
        loader.nn_upload( GARBAGE )


@nn_upload_cameras
def test_is_upload_supported( loader ):
    require_gmsl_nn_fw( loader )
    assert loader.is_upload_supported() == ( True, "" )   # a locked camera too: its FW checks the package


@nn_upload_cameras
def test_model_info( loader ):
    require_min_fw_version( loader, NN_INFO_MIN_FW, "NN_INFO" )
    require_gmsl_nn_fw( loader )
    info = json.loads( loader.get_model_info( 2 ) )
    log.debug( f"model info: {info}" )
    assert { 'present', 'generation', 'frame_size', 'frame_height' } <= info.keys()
    assert ( 'metadata' in info ) == info['present']


@nn_upload_cameras
def test_unsupported_options( loader ):
    for kwargs, message in ( ( { 'target': rs.nn_target.ddr }, "only the flash target" ),
                             ( { 'slot': 1 }, "slot 1 is not supported" ),
                             ( { 'slot': 3 }, "slot 3 is not supported" ),
                             ( { 'activate': False }, "without activating" ) ):
        with pytest.raises( RuntimeError, match=message ):
            loader.nn_upload( GARBAGE, **kwargs )


@nn_upload_cameras
def test_size_limits( loader ):
    start = time.monotonic()
    for data, message in ( ( b"", "empty" ), ( bytes( MAX_FILE_SIZE + 1 ), "at most" ) ):
        with pytest.raises( RuntimeError, match=message ):
            loader.nn_upload( data )
    assert time.monotonic() - start < 1   # refused before any transfer


@nn_upload_cameras
def test_refused_while_streaming( loader, perception ):
    sensor, profile = perception
    def upload():
        with pytest.raises( RuntimeError, match="stop the Object Detection stream" ):
            loader.nn_upload( GARBAGE )
    assert frames_for( sensor, profile, 2, upload ) > 0


@nn_upload_cameras
def test_locked_camera_refuses_unsigned_package( loader ):
    if not is_locked( loader ):
        pytest.skip( "Camera is not locked" )
    require_gmsl_nn_fw( loader )
    # FW with the package signature check answers -65; FW before it refuses any upload to a locked camera (-4)
    with pytest.raises( RuntimeError, match=r"\((-65|-4)\)" ):
        loader.nn_upload( UNSIGNED_HEADER )


@nn_upload_cameras
def test_bad_package_rejected( loader ):
    require_gmsl_nn_fw( loader )
    progress = []
    with pytest.raises( RuntimeError, match="NN upload failed" ):
        loader.nn_upload( GARBAGE, callback=progress.append )
    log.debug( f"progress: {progress}" )
    assert all( 0 <= p < 1 for p in progress )   # never reports completion
    assert progress == sorted( progress )

    # The device is ready for the next upload. GARBAGE has no package magic, so the FW rejects it before the commit: the
    # stored model survives (checked on a D585, FW 7.61.47203: its detections on a DDT-injected scene unchanged after).
    assert loader.is_upload_supported() == ( True, "" )
