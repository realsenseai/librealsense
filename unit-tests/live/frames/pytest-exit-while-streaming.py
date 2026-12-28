# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Python exiting while frames are delivered to a sensor.start() callback used to abort the process
# ("FATAL: exception not rethrown"). Each run is a child process that exits without stopping.

import os
import sys
import subprocess
import time

import pytest
import pyrealsense2 as rs

pytestmark = [
    pytest.mark.device( "D400*" ),
]

RUNS = 5


def test_exit_while_streaming( test_device ):
    dev, _ = test_device
    env = os.environ.copy()
    env['PYTHONPATH'] = os.pathsep.join( [os.path.dirname( rs.__file__ )] + [p for p in sys.path if p] )
    for i in range( RUNS ):
        child = subprocess.run( [sys.executable, __file__, dev.get_info( rs.camera_info.serial_number )], env=env,
                                timeout=60, capture_output=True, text=True )
        assert child.returncode == 0, f'run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}'


def _run_child( serial ):
    from rspy import devices
    end = time.time() + devices.MAX_ENUMERATION_TIME
    dev = None
    while dev is None and time.time() < end:
        dev = next( ( d for d in rs.context().query_devices() if d.get_info( rs.camera_info.serial_number ) == serial ), None )
        time.sleep( 0.1 )
    assert dev, f'device {serial} not found'
    sensor = dev.first_depth_sensor()
    profiles = sensor.get_stream_profiles()
    default = next( p.as_video_stream_profile() for p in profiles if p.is_default() and p.stream_type() == rs.stream.depth )
    size = ( default.width(), default.height() )
    def at_size( p ):
        return p.is_video_stream_profile() and ( p.as_video_stream_profile().width(), p.as_video_stream_profile().height() ) == size
    # Depth and IR at the highest frame rate, for many callbacks in flight at exit
    fps = max( p.fps() for p in profiles if at_size( p ) and p.format() == rs.format.z16 )
    sensor.open( [p for p in profiles if at_size( p ) and p.fps() == fps and p.format() in ( rs.format.z16, rs.format.y8 )] )
    frames = []
    sensor.start( lambda f: frames.append( f.get_frame_number() ) )
    end = time.time() + 10
    while not frames and time.time() < end:
        time.sleep( 0.05 )
    assert frames, 'no frames received'
    time.sleep( 0.5 )
    return dev, sensor


if __name__ == '__main__':
    alive = _run_child( sys.argv[1] )  # exit as a script does: still streaming, without stop()
