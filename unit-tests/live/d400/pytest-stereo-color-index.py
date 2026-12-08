# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D401/D405 color numbering: ISP color is Color 0, as on every other D400. The raw dual-RGB pair (FW with the
# raw path only) is numbered like IR, as on the D585 2C: Color 1 is the left imager and Color 2 the right one.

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


def test_color_indexes( test_device ):
    dev, _ = test_device
    indexes = color_indexes( dev )
    log.debug( "color stream indexes: %s", sorted( indexes ) )
    assert indexes in ( { 0 }, { 0, 1, 2 } ), f"color indexes {sorted( indexes )}, expected Color 0 and optionally Color 1 + 2"


def test_color_names( test_device ):
    dev, _ = test_device
    for s in dev.query_sensors():
        for p in s.get_stream_profiles():
            if p.stream_type() == rs.stream.color:
                expected = f"Color {p.stream_index()}" if p.stream_index() else "Color"
                assert p.stream_name() == expected, f"{p} is named '{p.stream_name()}'"


def test_default_config_streams_color0( test_device ):
    """The default pipeline configuration picks the ISP Color 0 and streams it."""
    dev, ctx = test_device
    pipe = rs.pipeline( ctx )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    profile = pipe.start( cfg )
    try:
        colors = [s for s in profile.get_streams() if s.stream_type() == rs.stream.color]
        assert [s.stream_index() for s in colors] == [0], f"default color streams: {colors}"
        color = None
        for _ in range( 30 ):
            color = pipe.wait_for_frames().get_color_frame()
            if color:
                break
        assert color, "no color frame"
        assert color.get_profile().stream_index() == 0
    finally:
        pipe.stop()

