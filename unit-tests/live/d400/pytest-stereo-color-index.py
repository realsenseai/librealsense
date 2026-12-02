# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D401/D405 color comes from the stereo imagers, so it is numbered like IR: Color 1 is the left imager and
# Color 2 (raw dual-RGB FW only) the right one, as on the D585 2C. Index 0 is kept for a dedicated RGB sensor.

import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each( "D401", "D405" ),
]


def color_indexes( dev ):
    return { p.stream_index()
             for s in dev.query_sensors() for p in s.get_stream_profiles()
             if p.stream_type() == rs.stream.color }


def test_color_is_numbered_like_ir( test_device ):
    dev, _ = test_device
    indexes = color_indexes( dev )
    log.debug( "color stream indexes: %s", sorted( indexes ) )
    assert 1 in indexes, f"no Color 1 (left imager) profile; color indexes are {sorted( indexes )}"
    assert indexes <= { 1, 2 }, f"color indexes {sorted( indexes )}, expected Color 1 and optionally Color 2"


def test_color_names( test_device ):
    dev, _ = test_device
    for s in dev.query_sensors():
        for p in s.get_stream_profiles():
            if p.stream_type() == rs.stream.color:
                assert p.stream_name() == f"Color {p.stream_index()}", f"{p} is named '{p.stream_name()}'"


def test_default_config_streams_color1( test_device ):
    """The default pipeline configuration picks Color 1 (the left imager) and streams it."""
    dev, ctx = test_device
    pipe = rs.pipeline( ctx )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    profile = pipe.start( cfg )
    try:
        colors = [s for s in profile.get_streams() if s.stream_type() == rs.stream.color]
        assert [s.stream_index() for s in colors] == [1], f"default color streams: {colors}"
        color = None
        for _ in range( 30 ):
            color = pipe.wait_for_frames().get_color_frame()
            if color:
                break
        assert color, "no color frame"
        assert color.get_profile().stream_index() == 1
    finally:
        pipe.stop()


def test_color_by_index( test_device ):
    """An explicit request for Color 1 resolves; one for Color 0 does not."""
    dev, ctx = test_device
    serial = dev.get_info( rs.camera_info.serial_number )
    pipe = rs.pipeline( ctx )

    cfg = rs.config()
    cfg.enable_device( serial )
    cfg.enable_stream( rs.stream.color, 1 )
    assert cfg.can_resolve( rs.pipeline_wrapper( pipe ) ), "Color 1 request does not resolve"

    cfg = rs.config()
    cfg.enable_device( serial )
    cfg.enable_stream( rs.stream.color, 0 )
    assert not cfg.can_resolve( rs.pipeline_wrapper( pipe ) ), "a Color 0 request resolves"


def test_disable_stream_color( test_device ):
    """disable_stream( color ) removes color from the default configuration, though there is no Color 0."""
    dev, ctx = test_device
    pipe = rs.pipeline( ctx )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    cfg.disable_stream( rs.stream.color )
    streams = cfg.resolve( rs.pipeline_wrapper( pipe ) ).get_streams()
    assert streams, "nothing left to stream"
    assert not [s for s in streams if s.stream_type() == rs.stream.color], f"color still enabled: {streams}"
