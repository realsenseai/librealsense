# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import time
import pytest
import logging
from rspy import test, config_file
from rspy.timer import Timer
import rspy.log
from pytest_check import check

log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.dds,
]

# A device publishing the Object Detection Distance under the name current FW uses, until FW renames it
MOCK_SERIAL = "123456789016"


if rspy.log.nested is not None:
    ###############################################################################################################
    # The server is a mock DDS device
    #
    import pyrealdds as dds

    dds.debug( log.isEnabledFor( logging.DEBUG ), rspy.log.nested )

    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), "od-old-name-server" )

    device_info = dds.message.device_info.from_json( {
        "name": "Test OD Device current FW",
        "serial": MOCK_SERIAL,
        "product-line": "D400",
        "topic-root": "realsense/test-librs-object-detection-old/" + MOCK_SERIAL
    } )

    od = dds.object_detection_stream_server( 'ObjectDetection', 'Perception' )  # as the D555 FW names it
    od.init_profiles( [dds.perception_stream_profile( 30 )], 0 )
    od.init_options( [dds.option.from_json( ['Object Distance', 0, 0, 1, 1, 0, 'The name current FW publishes'] )] )
    depth = dds.depth_stream_server( 'Depth', 'Stereo Module' )  # LibRS expects a depth sensor
    depth.init_profiles( [dds.video_stream_profile( 30, dds.video_encoding.z16, 640, 480 )], 0 )
    depth.init_options( [] )
    server = dds.device_server( participant, device_info.topic_root )
    server.init( [od, depth], [], {} )
    server.broadcast( device_info )

else:
    ###############################################################################################################
    # The client is LibRS
    #
    log.nested = 'C  '

    from rspy import librs as rs

    @pytest.fixture(scope='module')
    def device():
        with test.remote.fork( script=__file__, nested_indent=None ):
            context = rs.context( { 'dds': { 'enabled': True, 'domain': config_file.get_domain_from_config_file_or_default() }} )
            timer = Timer( 10 )
            timer.start()
            # Our mock, picked out by serial - another device may be broadcasting on the same domain
            while not timer.has_expired():
                dev = next( ( d for d in context.query_devices( rs.only_sw_devices )
                              if d.get_info( rs.camera_info.serial_number ) == MOCK_SERIAL ), None )
                if dev:
                    break
                time.sleep( 0.5 )
            else:
                raise TimeoutError( f"timed out waiting for mock device {MOCK_SERIAL}" )
            yield dev
            del dev, context

    #############################################################################################
    #
    def test_old_name_maps_to_object_detection_distance(device):
        """Current FW's 'Object Distance' is Object Detection Distance, owned by the Object Detection stream."""
        perception = next( s for s in device.query_sensors() if s.get_info( rs.camera_info.name ) == 'Perception' )
        check.equal( perception.get_stream_profiles()[0].stream_name(), 'Object Detection' )
        assert perception.supports( rs.option.object_detection_distance )
        check.equal( perception.get_option_stream( rs.option.object_detection_distance ), rs.stream.object_detection )
        perception.set_option( rs.option.object_detection_distance, 1 )
        check.equal( perception.get_option( rs.option.object_detection_distance ), 1. )
