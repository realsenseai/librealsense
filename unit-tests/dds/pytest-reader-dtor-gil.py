# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Destroying a topic_reader from Python while FastDDS is inside its on_data_available callback must not deadlock:
# the destructor waits for the callback, and the callback waits for the GIL

import os
import sys
import subprocess
import time
import logging

import pytest

log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.dds,
]

CHILDREN = 5
RUNS_PER_CHILD = 10   # on the unfixed code ~1 in 10 runs hangs
CHILD_TIMEOUT = 30    # seconds; a run takes ~0.3 second


def test_reader_destroyed_during_callback():
    # conftest exports PYTHONPATH so the children find the built pyrealdds
    topic = f'rt/reader-dtor-gil-{os.getpid()}'
    writer = subprocess.Popen( [sys.executable, __file__, '--writer', topic] )
    try:
        hangs = 0
        for i in range( CHILDREN ):
            try:
                child = subprocess.run( [sys.executable, __file__, '--reader', topic], timeout=CHILD_TIMEOUT,
                                        capture_output=True, text=True )
            except subprocess.TimeoutExpired as e:
                hangs += 1
                out = e.stdout or ''
                out = out if isinstance( out, str ) else out.decode()  # bytes on POSIX, str on Windows
                log.error( f'reader process {i} hung after {out.count( "done" )}/{RUNS_PER_CHILD} runs' )
                continue
            assert child.returncode == 0, f'reader process {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}'
            assert writer.poll() is None, 'writer exited'
        assert hangs == 0, f'{hangs}/{CHILDREN} reader processes hung while destroying the reader'
    finally:
        writer.kill()
        writer.wait()


def _participant( name ):
    import pyrealdds as dds
    from rspy import config_file
    participant = dds.participant()
    participant.init( config_file.get_domain_from_config_file_or_default(), name )
    return participant


def _run_writer( topic ):
    import pyrealdds as dds
    participant = _participant( 'reader-dtor-gil-writer' )
    writer = dds.topic_writer( dds.message.flexible.create_topic( participant, topic ) )
    writer.run( dds.topic_writer.qos() )
    end = time.time() + 600  # killed by the test well before
    while time.time() < end:
        dds.message.flexible( '{"n":1}' ).write_to( writer )
        time.sleep( 0.0002 )


def _run_reader( topic ):
    import pyrealdds as dds
    participant = _participant( 'reader-dtor-gil-reader' )
    reader = dds.topic_reader( dds.message.flexible.create_topic( participant, topic ) )
    received = []
    def on_data_available( r ):
        while dds.message.flexible.take_next( r ):
            received.append( 1 )
    reader.on_data_available( on_data_available )
    reader.run( dds.topic_reader.qos() )
    while not received:
        time.sleep( 0.05 )
    time.sleep( 0.1 )
    # the reader is destroyed on return, while the writer floods it


if __name__ == '__main__':
    role, topic = sys.argv[1:3]
    if role == '--writer':
        _run_writer( topic )
    elif role == '--reader':
        for i in range( RUNS_PER_CHILD ):
            _run_reader( topic )
            print( 'run', i, 'done', flush=True )
        # Skip finalization: a callback still in flight may hold the reader and call into a finalizing interpreter
        os._exit( 0 )
