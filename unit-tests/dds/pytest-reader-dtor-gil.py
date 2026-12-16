# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Destroying a topic_reader from Python while FastDDS is inside its on_data_available callback must not deadlock:
# the destructor waits for the callback, and the callback waits for the GIL

import os
import subprocess
import sys
import pytest
from rspy import config_file
import logging
log = logging.getLogger(__name__)

pytestmark = [pytest.mark.dds]

CHILDREN = 5
RUNS_PER_CHILD = 20   # on the unfixed code ~1 in 20 runs hangs
CHILD_TIMEOUT = 30    # seconds; a run takes ~0.3 second

WRITER = '''
import pyrealdds as dds, sys, time
p = dds.participant()
p.init( int( sys.argv[1] ), 'reader-dtor-gil-writer' )
w = dds.topic_writer( dds.message.flexible.create_topic( p, sys.argv[2] ) )
w.run( dds.topic_writer.qos() )
while True:
    dds.message.flexible( '{"n":1}' ).write_to( w )
    time.sleep( 0.0002 )
'''

READER = f'''
import pyrealdds as dds, os, sys, time
def run():
    p = dds.participant()
    p.init( int( sys.argv[1] ), 'reader-dtor-gil-reader' )
    r = dds.topic_reader( dds.message.flexible.create_topic( p, sys.argv[2] ) )
    n = []
    def cb( rd ):
        while dds.message.flexible.take_next( rd ):
            n.append( 1 )
    r.on_data_available( cb )
    r.run( dds.topic_reader.qos() )
    while not n:
        time.sleep( .05 )
    time.sleep( .1 )
for i in range( {RUNS_PER_CHILD} ):
    run()  # the reader is destroyed here, while the writer floods it
    print( 'run', i, 'done', flush=True )
# Skip finalization: a callback still in flight may hold the reader and call into a finalizing interpreter
os._exit( 0 )
'''


def _python( code, domain, topic ):
    env = dict( os.environ, PYTHONPATH=os.pathsep.join( p for p in sys.path if p ) )
    return subprocess.Popen( [sys.executable, '-c', code, str( domain ), topic], env=env,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True )


@pytest.fixture
def writer():
    domain = config_file.get_domain_from_config_file_or_default()
    topic = f'rt/reader-dtor-gil-{os.getpid()}'
    proc = _python( WRITER, domain, topic )
    yield domain, topic, proc
    proc.kill()
    proc.wait()


def test_reader_destroyed_during_callback( writer ):
    domain, topic, writer_proc = writer
    hangs = 0
    for i in range( CHILDREN ):
        proc = _python( READER, domain, topic )
        try:
            out, _ = proc.communicate( timeout=CHILD_TIMEOUT )
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
            hangs += 1
            log.error( f'reader process {i} hung after {out.count( " done" )}/{RUNS_PER_CHILD} runs' )
        else:
            assert proc.returncode == 0, f'reader process {i} exited with {proc.returncode}:\n{out}'
        assert writer_proc.poll() is None, f'writer exited:\n{writer_proc.communicate()[0]}'
    assert hangs == 0, f'{hangs}/{CHILDREN} reader processes hung while destroying the reader'
