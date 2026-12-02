# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# frameset.get_color_frame() without an index returns the color frame with the lowest index: "Color" on most
# cameras, "Color 1" where color comes from the stereo imagers (D401, D405, D585 2C). With an index it returns
# exactly that color stream. A software device drives the syncer with known streams and no hardware.

import pyrealsense2 as rs

W = 64
H = 48
BPP = 3
FPS = 30
PIXELS = bytearray( b'\x00' * ( W * H * BPP ) )


def frameset_of( indexes ):
    """Push one RGB8 frame on each color stream index (all with the same timestamp) and return the frameset."""
    dev = rs.software_device()
    sensor = dev.add_sensor( "sensor" )
    for uid, index in enumerate( indexes ):
        s = rs.video_stream()
        s.type = rs.stream.color
        s.index = index
        s.uid = uid
        s.width = W
        s.height = H
        s.fps = FPS
        s.bpp = BPP
        s.fmt = rs.format.rgb8
        sensor.add_video_stream( s )
    profiles = sensor.get_stream_profiles()
    syncer = rs.syncer( 100 )
    sensor.open( profiles )
    sensor.start( syncer )
    try:
        best = None
        for n in range( 5 ):
            for p in profiles:
                f = rs.software_video_frame()
                f.pixels = PIXELS
                f.stride = W * BPP
                f.bpp = BPP
                f.timestamp = n * 1000. / FPS
                f.domain = rs.timestamp_domain.hardware_clock
                f.frame_number = n
                f.profile = p.as_video_stream_profile()
                sensor.on_video_frame( f )
            while True:
                fs = syncer.poll_for_frames()
                if not fs:
                    break
                if best is None or fs.size() > best.size():
                    best = fs
        assert best is not None and best.size() == len( indexes ), f"no frameset with all of {indexes}"
        return best
    finally:
        sensor.stop()
        sensor.close()


def index_of( f ):
    return f.get_profile().stream_index() if f else None


def test_stereo_imager_colors():
    fs = frameset_of( [1, 2] )
    assert index_of( fs.get_color_frame() ) == 1
    assert index_of( fs.get_color_frame( 1 ) ) == 1
    assert index_of( fs.get_color_frame( 2 ) ) == 2
    assert not fs.get_color_frame( 0 )


def test_single_stereo_imager_color():
    fs = frameset_of( [1] )
    assert index_of( fs.get_color_frame() ) == 1
    assert not fs.get_color_frame( 0 )


def test_color_0_comes_first():
    fs = frameset_of( [2, 0, 1] )
    assert index_of( fs.get_color_frame() ) == 0
    assert index_of( fs.get_color_frame( 2 ) ) == 2
