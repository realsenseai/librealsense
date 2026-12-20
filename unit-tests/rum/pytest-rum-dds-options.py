# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Only DDS devices have enum (string) options, so a mock DDS server supplies one.

import pytest
from rspy import test, config_file
import rspy.log

dds = pytest.importorskip( "pyrealdds" )   # skip on a build without DDS

pytestmark = [ pytest.mark.dds ]

DEVICE_NAME = "RUM options device"

if rspy.log.nested is not None:
    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), "server" )
    device_info = dds.message.device_info.from_json( {
        "name": DEVICE_NAME,
        "topic-root": "rum-options/device",
        "product-line": "D400"
    } )
    depth = dds.depth_stream_server( "depth", "depth" )
    depth.init_profiles( [ dds.video_stream_profile( 30, dds.video_encoding.z16, 10, 10 ) ], 0 )
    depth.init_options( [
        dds.option.from_json( [ "Visual Preset", "Default", [ "Default", "Preset-1", "Preset-2" ], "Default", "Enum" ] ) ] )
    server = dds.device_server( participant, device_info.topic_root )
    server.init( [ depth ], [], {} )
    server.broadcast( device_info )

else:
    from rspy import librs as rs

    def test_enum_choice_recorded_by_index( rum_report ):
        with test.remote.fork( script=__file__, nested_indent=None ):
            context = rs.context( { "dds": { "enabled": True, "domain": config_file.get_domain_from_config_file_or_default() } } )
            dev = rs.wait_for_devices( context, rs.only_sw_devices, n=1. )
            sensor = dev.first_depth_sensor()
            sensor.set_option_value( rs.option.visual_preset, "Preset-2" )
            entry = next( d for key, d in rum_report()["devices"].items() if key.startswith( DEVICE_NAME ) )
            last_value = entry.get( "options_changed", {} ).get( str( rs.option.visual_preset ), {} ).get( "last_value" )
            assert last_value == sensor.get_option( rs.option.visual_preset ) == 2
