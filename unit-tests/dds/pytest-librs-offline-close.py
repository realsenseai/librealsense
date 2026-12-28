# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import gc
import time
import pytest
import logging
from rspy import test, config_file
from rspy.timer import Timer
import rspy.log

log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.dds,
]

# A device that drops off the network while a stream is open and then comes back. The client keeps
# the same device object across the outage, so state that survived the outage must not poison it.
WIDTH = 1280
HEIGHT = 800
DEPTH_FPS = 15

MOCK_SERIAL = "123456789013"


if rspy.log.nested is not None:
    ###############################################################################################################
    # The server is a mock DDS device
    #
    import pyrealdds as dds

    dds.debug( log.isEnabledFor( logging.DEBUG ), rspy.log.nested )

    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), "offline-close-server" )

    device_info = dds.message.device_info.from_json( {
        "name": "RealSense D555",
        "serial": MOCK_SERIAL,
        "product-line": "D500",
        "topic-root": "realdds/D555_" + MOCK_SERIAL
    } )

    def intrinsics():
        i = dds.video_intrinsics()
        i.width = WIDTH
        i.height = HEIGHT
        i.focal_length.x = 650.0
        i.focal_length.y = 650.0
        i.principal_point.x = WIDTH / 2
        i.principal_point.y = HEIGHT / 2
        i.distortion.model = dds.distortion_model.brown
        i.distortion.coeffs = [0.0, 0.0, 0.0, 0.0, 0.0]
        return set( [i] )

    def video_stream( stream, fps, encoding ):
        stream.init_profiles( [dds.video_stream_profile( fps, encoding, WIDTH, HEIGHT )], 0 )
        stream.init_options( [] )
        stream.set_intrinsics( intrinsics() )
        return stream

    def build_server():
        color = video_stream( dds.color_stream_server( "Color", "RGB Camera" ), 30, dds.video_encoding.rgb )
        depth = dds.depth_stream_server( "Depth", "Stereo Module" )
        depth.enable_metadata()
        video_stream( depth, DEPTH_FPS, dds.video_encoding.z16 )

        extr = dds.extrinsics()
        extr.rotation = ( 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0 )
        extr.translation = ( -0.059, 0.0, 0.0 )

        server = dds.device_server( participant, device_info.topic_root )
        server.init( [color, depth], [], { ("Depth", "Color"): extr } )
        server.on_control( lambda srv, id, control, reply: True )  # accept open-streams etc.
        return server, depth

    server, depth_server = build_server()

    def broadcast():
        server.broadcast( device_info )

    def disconnect():
        server.broadcast_disconnect()

    def start_depth():
        if depth_server.is_streaming():
            depth_server.stop_streaming()
        depth_server.start_streaming( dds.video_encoding.z16, WIDTH, HEIGHT )

    def publish_depth_metadata( timestamp_ns ):
        server.publish_metadata( { 'stream-name': 'Depth', 'header': { 'timestamp': timestamp_ns }, 'metadata': { 'Temperature': 40 } } )

    def publish_depth( timestamp_ns ):
        publish_depth_metadata( timestamp_ns )
        image = dds.message.image()
        image.width = WIDTH
        image.height = HEIGHT
        image.data = bytearray( WIDTH * HEIGHT * 2 )
        image.timestamp = dds.time.from_ns( timestamp_ns )
        depth_server.publish_image( image )

else:
    ###############################################################################################################
    # The client is LibRS
    #
    log.nested = 'C  '

    from rspy import librs as rs

    @pytest.fixture(scope='module')
    def remote_and_context():
        with test.remote.fork( script=__file__, nested_indent=None ) as remote:
            context = rs.context( { 'dds': { 'enabled': True, 'domain': config_file.get_domain_from_config_file_or_default() }} )
            try:
                yield remote, context
            finally:
                del context

    def find_mock(context):
        """Our mock, picked out by serial - a real camera may be broadcasting on the same domain."""
        for dev in context.query_devices( rs.only_sw_devices ):
            if dev.get_info( rs.camera_info.serial_number ) == MOCK_SERIAL:
                return dev
        return None

    def wait_for_mock(context, present=True, timeout=10):
        timer = Timer( timeout )
        timer.start()
        while True:
            try:
                dev = find_mock( context )
                if bool( dev ) == present:
                    return dev
            except RuntimeError as e:
                log.debug( f"device cannot be created while it goes offline: {e}" )
            if timer.has_expired():
                raise TimeoutError( f"timed out waiting for mock device {MOCK_SERIAL} to be {'found' if present else 'removed'}" )
            time.sleep( 0.5 )

    @pytest.fixture
    def mock_online(remote_and_context):
        """The mock is broadcast before the test and gone after it"""
        remote, context = remote_and_context
        remote.run( 'broadcast()' )
        yield
        remote.run( 'disconnect()' )
        wait_for_mock( context, present=False )

    def sensor_named(dev, name):
        return next( s for s in dev.query_sensors() if s.get_info( rs.camera_info.name ) == name )

    def profile_of(sensor, stream_type):
        return next( p for p in sensor.get_stream_profiles() if p.stream_type() == stream_type )

    #############################################################################################
    #
    def test_close_after_device_dropped_mid_stream(remote_and_context, mock_online):
        """A stream left open when the device drops offline must not break close() on any sensor once
        the device is back."""
        remote, context = remote_and_context
        dev = wait_for_mock( context )

        depth_sensor = sensor_named( dev, 'Stereo Module' )
        depth_sensor.open( profile_of( depth_sensor, rs.stream.depth ) )
        depth_sensor.start( rs.frame_queue( 10 ) )

        # The device goes away with the stream still open; closing it now cannot reach the device
        remote.run( 'disconnect()' )
        wait_for_mock( context, present=False )
        depth_sensor.stop()
        try:
            depth_sensor.close()
        except RuntimeError as e:
            log.info( f"close() while offline: {e}" )

        # Still holding 'dev', so the client reuses the same device object when it comes back
        remote.run( 'broadcast()' )
        new_dev = wait_for_mock( context )

        # Drop the first incarnation so its streams are released, as a real application would over time
        del depth_sensor, dev
        gc.collect()

        color_sensor = sensor_named( new_dev, 'RGB Camera' )
        color_sensor.open( profile_of( color_sensor, rs.stream.color ) )
        color_sensor.close()

        depth_sensor = sensor_named( new_dev, 'Stereo Module' )
        depth_sensor.open( profile_of( depth_sensor, rs.stream.depth ) )
        depth_sensor.close()

    def stream_depth(remote, dev, first_timestamp_ns):
        """Start depth and publish a few frames with metadata; returns the sensor, still streaming, and the
        temperature metadata of each frame that arrived (None if it had none)"""
        sensor = sensor_named( dev, 'Stereo Module' )
        sensor.open( profile_of( sensor, rs.stream.depth ) )
        queue = rs.frame_queue( 10 )
        sensor.start( queue )
        remote.run( 'start_depth()' )
        temperatures = []
        for i in range( 5 ):
            remote.run( f'publish_depth( {first_timestamp_ns + i * 1_000_000_000 // DEPTH_FPS} )' )
            try:
                frame = queue.wait_for_frame( 1000 )
            except RuntimeError:
                continue  # images are best-effort
            md = rs.frame_metadata_value.temperature
            temperatures.append( frame.get_frame_metadata( md ) if frame.supports_frame_metadata( md ) else None )
        return sensor, temperatures

    @pytest.mark.parametrize( 'stop_before_drop', [True, False], ids=['stopped', 'streaming'] )
    def test_old_device_does_not_block_metadata(remote_and_context, mock_online, stop_before_drop):
        """An old device object that streamed before the camera dropped, and is still referenced, must not keep the
        metadata from a new one, although the camera clock (and so the timestamps) restarted in between."""
        remote, context = remote_and_context
        old_dev = wait_for_mock( context )
        old_sensor, temperatures = stream_depth( remote, old_dev, 30_000_000_000 )
        assert 40 in temperatures
        if stop_before_drop:
            old_sensor.stop()
            old_sensor.close()
        remote.run( 'publish_depth_metadata( 31_000_000_000 )' )  # no image follows: stays queued if accepted
        time.sleep( 0.2 )

        remote.run( 'disconnect()' )
        wait_for_mock( context, present=False )
        remote.run( 'broadcast()' )
        new_sensor, temperatures = stream_depth( remote, wait_for_mock( context ), 10_000_000_000 )
        new_sensor.stop()
        new_sensor.close()
        if not stop_before_drop:
            old_sensor.stop()
        assert temperatures and None not in temperatures
