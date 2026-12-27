# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Custom NN frames parsed by the SDK, fed raw through a software device: no camera needed.
# Frames built here, and the FW writer's and a D585's frames that CMake downloads (see nn/CMakeLists.txt).

import os
import struct
import zlib
import numpy as np
import pytest
import pyrealsense2 as rs
from rspy import repo

DATA = os.path.join( repo.build, 'unit-tests', 'nn' )
MAGIC, VERSION, ERROR_FLAG = 0x4E4E5543, 0x0300, 0x01
U8, S16 = int( rs.nn_dtype.u8 ), int( rs.nn_dtype.s16 )
DTYPE_COUNT = len( rs.nn_dtype.__members__ )
_keep = []   # software frames point at their pixels


def round64( n ):
    return ( n + 63 ) // 64 * 64


def header( version, flags, payload, model_id, generation ):
    return struct.pack( '<IHBIIII', MAGIC, version, flags, len( payload ), model_id, generation, zlib.crc32( payload ) )


def make_frame( tensors, status=0, generation=0x2472D988, dtype=U8, model_id=0x1234ABCD ):
    """A version 3 frame as the D585 sends it: every part on a 64-byte boundary, padded to 1024 x H."""
    body = bytearray( 64 - 23 )
    body[:22] = struct.pack( '<dQIBB', 1234.5, 77, 76, len( tensors ), status )
    for i, t in enumerate( tensors ):
        th = bytearray( 64 )
        th[:6] = struct.pack( '<BBI', i, dtype, len( t ) )
        body += th + t + bytes( round64( len( t ) ) - len( t ) )
    frame = header( VERSION, ERROR_FLAG if status else 0, bytes( body ), model_id, generation ) + body
    return bytes( frame + bytes( -len( frame ) % 1024 ) )


def fix_crc( frame ):
    """Rewrites the CRC after a change to the payload, so only the change itself is tested."""
    size = struct.unpack_from( '<I', frame, 7 )[0]
    struct.pack_into( '<I', frame, 19, zlib.crc32( bytes( frame[23:23 + size] ) ) )
    return bytes( frame )


def data( n, first=1 ):
    return bytes( ( first + i ) % 256 for i in range( n ) )


def deliver( raw ):
    """The frame as the SDK hands it to an application."""
    width = 1024 if len( raw ) % 1024 == 0 else len( raw )
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid = rs.stream.custom_nn, 0, 0
    vs.width, vs.height, vs.fps, vs.bpp, vs.fmt = width, len( raw ) // width, 30, 1, rs.format.y8
    intrinsics = rs.intrinsics()
    intrinsics.width, intrinsics.height = vs.width, vs.height
    vs.intrinsics = intrinsics
    sd = rs.software_device()
    sensor = sd.add_sensor( 'Custom NN' )
    profile = sensor.add_video_stream( vs ).as_video_stream_profile()
    frame = rs.software_video_frame()
    frame.pixels = np.frombuffer( raw, dtype=np.uint8 )
    _keep.append( frame.pixels )
    frame.bpp, frame.stride = 1, width
    frame.timestamp, frame.domain, frame.frame_number = 10000, rs.timestamp_domain.hardware_clock, 5
    frame.profile = profile
    queue = rs.frame_queue( 1, True )
    sensor.open( profile )
    sensor.start( queue )
    sensor.on_video_frame( frame )
    f = queue.wait_for_frame( 5000 )
    sensor.stop()
    sensor.close()
    assert f.is_custom_nn_frame()
    return f.as_custom_nn_frame()


@pytest.fixture
def parse_errors():
    """The warnings logged for frames that fail to parse."""
    errors = []
    rs.reset_logger()
    rs.log_to_callback( rs.log_severity.warn, lambda severity, message: errors.append( message.raw() ) )
    yield errors
    rs.reset_logger()


def refused( raw, parse_errors ):
    """The parse error, after checking the frame gives the application no tensors."""
    del parse_errors[:]
    nn = deliver( raw )
    assert nn.tensor_count() == 0
    assert not nn.supports_frame_metadata( rs.frame_metadata_value.nn_status )
    return ' '.join( parse_errors )


def frame_file( name ):
    path = os.path.join( DATA, name )
    if not os.path.exists( path ):
        pytest.skip( f'{path} is missing: CMake downloads it (see nn/CMakeLists.txt)' )
    return open( path, 'rb' ).read()


def has_pattern( raw, t, offset ):
    """Byte k of output i's data is ( i * 37 + k ) mod 256."""
    return raw[offset:offset + t.size] == bytes( ( t.output_index * 37 + k ) % 256 for k in range( t.size ) )


def tensor_bytes( t ):
    return np.asarray( t.data ).view( np.uint8 ).tobytes()


def test_tensors():
    # Sizes around each 64-byte boundary, and six outputs as DAMO-YOLO
    tensors = [data( 1 ), data( 63, 10 ), data( 64, 20 ), data( 65, 30 ), data( 128, 40 ), data( 338, 50 )]
    raw = make_frame( tensors )
    assert len( raw ) == 2048
    nn = deliver( raw )
    assert ( nn.model_id(), nn.generation(), nn.status(), nn.source_frame_id() ) == ( 0x1234ABCD, 0x2472D988, rs.nn_status.ok, 76 )
    assert nn.get_frame_metadata( rs.frame_metadata_value.frame_counter ) == 77
    assert nn.get_frame_metadata( rs.frame_metadata_value.frame_timestamp ) == 1234500
    assert nn.status_message() == ''
    assert nn.tensor_count() == len( tensors )
    for i, ( t, expected ) in enumerate( zip( nn.tensors(), tensors ) ):
        assert ( t.output_index, int( t.dtype ), t.size ) == ( i, U8, len( expected ) )
        assert tensor_bytes( t ) == expected
        # No model description here, so each tensor is exposed raw: an empty name marks it
        assert ( t.name, t.layout, list( t.shape ), t.dequant_scale ) == ( '', '', [len( expected )], 0. )

    # A package without a model id
    assert deliver( make_frame( tensors, model_id=0 ) ).model_id() == 0


def test_frame_at_the_size_cap():
    # 1024 x 3072: one s16 tensor filling it
    raw = make_frame( [data( 1024 * 3072 - 128 )], dtype=S16 )
    assert len( raw ) == 1024 * 3072
    nn = deliver( raw )
    assert nn.tensor_count() == 1
    assert ( int( nn.tensor( 0 ).dtype ), nn.tensor( 0 ).size ) == ( S16, 1024 * 3072 - 128 )


def test_error_frames():
    # 64 bytes, the error flag, no tensors, as the FW's writer makes them
    for status in range( 1, 7 ):
        nn = deliver( make_frame( [], status ) )
        assert int( nn.status() ) == status
        assert nn.tensor_count() == 0
    messages = { ( 4, 0 ): "reset the camera", ( 4, 0x56ECB061 ): "Upload it again", ( 5, 1 ): "Inference failed",
                 ( 6, 1 ): "stopped the camera's DSP", ( 1, 1 ): "no Custom NN model description",
                 ( 2, 1 ): "didn't fit", ( 3, 1 ): "invalid", ( 9, 1 ): "couldn't run" }
    for ( status, generation ), text in messages.items():
        assert text in deliver( make_frame( [], status, generation ) ).status_message()
    assert "Reset the camera" in deliver( make_frame( [], 6, 1 ) ).status_message()

    # An error frame's tensors are never read, whatever its count says
    assert deliver( make_frame( [data( 64 )], 5 ) ).tensor_count() == 0


def test_invalid_frames( parse_errors ):
    good = make_frame( [data( 100 ), data( 6 )] )
    assert deliver( good ).tensor_count() == 2

    def changed( change, crc=False ):
        frame = bytearray( good )
        change( frame )
        return fix_crc( frame ) if crc else bytes( frame )

    def set_byte( i, value ):
        def change( frame ):
            frame[i] = value
        return change

    assert "magic" in refused( changed( set_byte( 0, good[0] ^ 1 ) ), parse_errors )
    # Versions 1 (the D555E test FW) and 2 (earlier D585 test images) are refused
    assert "unsupported version 0x100" in refused( changed( set_byte( 5, 0x01 ) ), parse_errors )
    assert "unsupported version 0x200" in refused( changed( set_byte( 5, 0x02 ) ), parse_errors )
    assert "CRC" in refused( changed( set_byte( 200, good[200] ^ 0xFF ) ), parse_errors )
    assert "63 bytes" in refused( good[:63], parse_errors )
    # payload_size counts bytes past the end of the buffer
    assert "payload size" in refused( good[:256], parse_errors )

    def big_tensor( frame ):
        frame[64 + 2] = frame[64 + 3] = 0xFF
    assert "past the payload" in refused( changed( big_tensor, crc=True ), parse_errors )
    # More tensors than the payload holds
    assert "tensor 2 header" in refused( changed( set_byte( 23 + 20, 3 ), crc=True ), parse_errors )
    assert "dtype" in refused( changed( set_byte( 64 + 1, DTYPE_COUNT ), crc=True ), parse_errors )
    # An s16 tensor of an odd number of bytes
    assert "dtype" in refused( make_frame( [data( 5 )], dtype=S16 ), parse_errors )


def test_host_built_frames( parse_errors ):
    raw = frame_file( 'v3_01_ok_model_id_42_1024x313.bin' )
    assert len( raw ) == 1024 * 313
    nn = deliver( raw )
    assert ( nn.model_id(), nn.generation(), nn.status() ) == ( 42, 0x1234ABCD, rs.nn_status.ok )
    assert struct.unpack_from( '<H', raw, 4 )[0] == VERSION and raw[6] == 0
    assert 23 + struct.unpack_from( '<I', raw, 7 )[0] == 320064
    assert nn.get_frame_metadata( rs.frame_metadata_value.frame_timestamp ) == 123456789
    assert nn.source_frame_id() == 136 + nn.get_frame_metadata( rs.frame_metadata_value.frame_counter )
    # The host writer pads each size to 64 bytes; a camera writes the real size (see the recorded frame below)
    offsets = [128, 15104, 15552, 75136, 76608, 314624]
    assert nn.tensor_count() == 6
    for i, ( t, offset ) in enumerate( zip( nn.tensors(), offsets ) ):
        assert ( t.output_index, int( t.dtype ) ) == ( i, S16 )
        assert tensor_bytes( t ) == raw[offset:offset + t.size]
        assert has_pattern( raw, t, offset )

    # model_id sits in the header, outside the CRC
    for model_id in ( 0, 0xFFFFFFFF ):
        frame = bytearray( raw )
        struct.pack_into( '<I', frame, 11, model_id )
        assert deliver( bytes( frame ) ).model_id() == model_id

    # Tensors in DSP order, their data not a multiple of 64 bytes
    small = frame_file( 'v3_04_ok_small_unaligned_1024x1.bin' )
    nn = deliver( small )
    assert nn.model_id() == 7
    assert 23 + struct.unpack_from( '<I', small, 7 )[0] == 576
    assert nn.tensor_count() == 3
    for t, ( index, offset, size ) in zip( nn.tensors(), [( 2, 128, 6 ), ( 0, 256, 130 ), ( 1, 512, 64 )] ):
        assert ( t.output_index, t.size ) == ( index, size )
        assert tensor_bytes( t ) == small[offset:offset + size]
        assert has_pattern( small, t, offset )

    # File 01 with one byte changed: a bad CRC, a frame that would end past the wire frame, an unknown version
    def changed( offset, value ):
        frame = bytearray( raw )
        frame[offset:offset + len( value )] = value
        return bytes( frame )
    assert "CRC" in refused( changed( 128, bytes( [raw[128] ^ 1] ) ), parse_errors )
    assert "payload size" in refused( changed( 7, struct.pack( '<I', 1024 * 313 ) ), parse_errors )
    assert "unsupported version 0x400" in refused( changed( 5, b'\x04' ), parse_errors )


def test_frame_recorded_on_a_d585():
    # DAMO-YOLO in slot 2, the second frame of a stream; a package without model_id gives 0
    raw = frame_file( 'd585_damo_yolo_1024x313.bin' )
    assert len( raw ) == 1024 * 313
    nn = deliver( raw )
    assert ( nn.model_id(), nn.generation(), nn.status(), nn.source_frame_id() ) == ( 0, 0xD3B4048D, rs.nn_status.ok, 6 )
    assert nn.get_frame_metadata( rs.frame_metadata_value.frame_counter ) == 1
    assert struct.unpack_from( '<H', raw, 4 )[0] == VERSION and raw[6] == 0
    assert 23 + struct.unpack_from( '<I', raw, 7 )[0] == 320064
    # Each size is the tensor's element count x 2, the data padded with zeros to the next 64 bytes
    offsets = [128, 15104, 15552, 75136, 76608, 314624]
    sizes = [14872, 338, 59488, 1352, 237952, 5408]
    assert nn.tensor_count() == 6
    for i, ( t, offset, size ) in enumerate( zip( nn.tensors(), offsets, sizes ) ):
        assert ( t.output_index, int( t.dtype ), t.size ) == ( i, S16, size )
        assert tensor_bytes( t ) == raw[offset:offset + size]
        assert raw[offset + size:round64( offset + size )] == bytes( round64( offset + size ) - offset - size )
