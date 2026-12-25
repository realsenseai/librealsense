# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# A Custom NN frame survives recording and playback: no camera needed (a software device)

import os
import numpy as np
import pytest
import pyrealsense2 as rs
from rspy import repo

# Downloaded by CMake (see nn/CMakeLists.txt)
FRAME = os.path.join( repo.build, 'unit-tests', 'nn', 'v3_04_ok_small_unaligned_1024x1.bin' )
pytestmark = pytest.mark.skipif( not os.path.exists( FRAME ), reason=f'{FRAME} is missing: CMake downloads it' )


def custom_nn_stream():
    intrinsics = rs.intrinsics()
    intrinsics.width, intrinsics.height = 1024, 1
    vs = rs.video_stream()
    vs.type, vs.index, vs.uid = rs.stream.custom_nn, 0, 0
    vs.width, vs.height, vs.fps, vs.bpp, vs.fmt = 1024, 1, 30, 1, rs.format.y8
    vs.intrinsics = intrinsics
    return vs


def test_custom_nn_record_and_playback( tmp_path ):
    raw = open( FRAME, 'rb' ).read()
    filename = str( tmp_path / 'custom-nn.db3' )

    sd = rs.software_device()
    sensor = sd.add_sensor( 'Custom NN' )
    profile = sensor.add_video_stream( custom_nn_stream() ).as_video_stream_profile()
    frame = rs.software_video_frame()
    frame.pixels = np.frombuffer( raw, dtype=np.uint8 )
    frame.bpp, frame.stride = 1, 1024
    frame.timestamp, frame.domain, frame.frame_number = 10000, rs.timestamp_domain.hardware_clock, 5
    frame.profile = profile

    recorder = rs.recorder( filename, sd )
    sensor.open( profile )
    sensor.start( rs.syncer() )
    sensor.on_video_frame( frame )
    sensor.stop()
    sensor.close()
    recorder.pause()
    recorder = None

    player = rs.context().load_device( filename )
    player.set_real_time( False )
    s = player.query_sensors()[0]
    played = s.get_stream_profiles()
    assert [p.stream_name() for p in played] == ['Custom NN']
    sync = rs.syncer()
    s.open( played )
    s.start( sync )
    frames = []
    ok, fs = sync.try_wait_for_frames()
    while ok:
        frames += [f for f in fs if f.is_custom_nn_frame()]
        ok, fs = sync.try_wait_for_frames()
    s.stop()
    s.close()

    assert len( frames ) == 1
    nn = frames[0].as_custom_nn_frame()
    assert ( nn.get_frame_number(), nn.status(), nn.model_id(), nn.tensor_count() ) == ( 5, rs.nn_status.ok, 7, 3 )
    # output index, offset and size, as pytest-custom-nn-frames.py reads the same file
    for t, ( index, offset, size ) in zip( nn.tensors(), [( 2, 128, 6 ), ( 0, 256, 130 ), ( 1, 512, 64 )] ):
        assert ( t.output_index, t.size ) == ( index, size )
        assert np.asarray( t.data ).view( np.uint8 ).tobytes() == raw[offset:offset + size]
