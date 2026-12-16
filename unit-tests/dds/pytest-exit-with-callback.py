# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Python exiting while a FastDDS thread delivers to a reader callback used to abort the process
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


def _env():
    env = os.environ.copy()
    env['PYTHONPATH'] = os.pathsep.join( [p for p in sys.path if p] )
    return env


def test_exit_with_reader_callback():
    writer = subprocess.Popen( [sys.executable, __file__, '--writer'], env=_env() )
    try:
        for i in range( RUNS ):
            child = subprocess.run( [sys.executable, __file__, '--reader'], env=_env(), timeout=30,
                                    capture_output=True, text=True )
            assert child.returncode == 0, f'run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}'
    finally:
        writer.kill()
        writer.wait()


def _participant( name ):
    import pyrealdds as dds
    from rspy import config_file
    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), name )
    return participant


def _run_writer():
    import pyrealdds as dds
    participant = _participant( 'exit-writer' )
    writer = dds.topic_writer( dds.message.flexible.create_topic( participant, TOPIC ) )
    writer.run( dds.topic_writer.qos() )
    end = time.time() + 120  # killed by the test well before
    while time.time() < end:
        dds.message.flexible( '{"n":1}' ).write_to( writer )
        time.sleep( 0.0002 )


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
    end = time.time() + 10
    while not received and time.time() < end:
        time.sleep( 0.05 )
    assert received, 'no messages received'
    time.sleep( 0.5 )
    return participant, reader


if __name__ == '__main__':
    if sys.argv[1:] == ['--writer']:
        _run_writer()
    elif sys.argv[1:] == ['--reader']:
        alive = _run_reader()  # exit as a script does: the reader still alive and messages arriving
