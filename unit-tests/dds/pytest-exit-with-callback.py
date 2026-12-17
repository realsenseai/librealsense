# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Python exiting while a FastDDS thread delivers to a callback used to abort the process
# ("FATAL: exception not rethrown"). Each run is a child process that exits without stopping.

import os
import sys
import subprocess
import time

import pytest

pytestmark = [
    pytest.mark.dds,
]

RUNS = 5
TOPIC = 'rt/exit-with-callback'
TOPIC_ROOT = 'exit-with-callback/device'


def _env():
    env = os.environ.copy()
    env['PYTHONPATH'] = os.pathsep.join( [p for p in sys.path if p] )
    return env


@pytest.mark.parametrize( 'sender, receiver', [( '--writer', '--reader' ), ( '--server', '--notified' )] )
def test_exit_with_callback( sender, receiver ):
    source = subprocess.Popen( [sys.executable, __file__, sender], env=_env() )
    try:
        for i in range( RUNS ):
            child = subprocess.run( [sys.executable, __file__, receiver], env=_env(), timeout=30,
                                    capture_output=True, text=True )
            assert child.returncode == 0, f'run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}'
    finally:
        source.kill()
        source.wait()


def _participant( name ):
    import pyrealdds as dds
    from rspy import config_file
    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), name )
    return participant


def _send( send_one, interval ):
    end = time.time() + 120  # killed by the test well before
    while time.time() < end:
        send_one()
        time.sleep( interval )


def _run_writer():
    import pyrealdds as dds
    participant = _participant( 'exit-writer' )
    writer = dds.topic_writer( dds.message.flexible.create_topic( participant, TOPIC ) )
    writer.run( dds.topic_writer.qos() )
    _send( lambda: dds.message.flexible( '{"n":1}' ).write_to( writer ), 0.0002 )


def _run_server():
    import pyrealdds as dds
    participant = _participant( 'exit-server' )
    stream = dds.color_stream_server( 's1', 'sensor' )
    stream.init_profiles( [dds.video_stream_profile( 9, dds.video_encoding.rgb, 10, 10 )], 0 )
    server = dds.device_server( participant, TOPIC_ROOT )
    server.init( [stream], [], {} )
    _send( lambda: server.publish_notification( { 'id': 'exit-test' } ), 0.01 )  # faster crowds out device init


def _wait_for( received ):
    end = time.time() + 10
    while not received and time.time() < end:
        time.sleep( 0.05 )
    assert received, 'nothing received'
    time.sleep( 0.5 )


def _run_reader():
    import pyrealdds as dds
    participant = _participant( 'exit-reader' )
    reader = dds.topic_reader( dds.message.flexible.create_topic( participant, TOPIC ) )
    received = []
    def on_data_available( r ):
        while dds.message.flexible.take_next( r ):
            received.append( 1 )
    reader.on_data_available( on_data_available )
    reader.run( dds.topic_reader.qos() )
    _wait_for( received )
    return participant, reader


def _run_notified():
    import pyrealdds as dds
    participant = _participant( 'exit-client' )
    info = dds.message.device_info()
    info.name = 'exit-device'
    info.topic_root = TOPIC_ROOT
    device = dds.device( participant, info )
    device.wait_until_ready()
    received = []
    subscription = device.on_notification( lambda device, id, data: received.append( id ) )
    _wait_for( received )
    return participant, device, subscription


if __name__ == '__main__':
    # Exit as a script does: the receiver still alive and messages arriving
    alive = { '--writer': _run_writer, '--server': _run_server,
              '--reader': _run_reader, '--notified': _run_notified }[sys.argv[1]]()
