# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# GMSL stream starts in a CUDA zero-copy build must not fail when RAM is full.
# Zero-copy captures GMSL frames into USERPTR buffers that are also registered with CUDA. Registering a buffer before
# its first VIDIOC_QBUF made the QBUF fail with "Bad address" or "Cannot allocate memory" whenever the kernel had to
# move the buffer's pages out of CMA, which happens when page cache fills RAM. The test fills RAM with page cache,
# then starts and stops depth + color many times.

import os
import platform
import tempfile
import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)


pytestmark = [
    pytest.mark.device_each( "D585" ),          # one camera is enough: the fixture writes a RAM-sized file per camera
    pytest.mark.device_type( "GMSL" ),          # USB and DDS don't capture into USERPTR buffers
    pytest.mark.device_exclude( "Dual RGB" ),   # the dedicated sensor run covers the D585 capture path
    pytest.mark.skipif( platform.machine() != "aarch64", reason="zero-copy needs CUDA, built on Jetson only" ),
    pytest.mark.context( "nightly" ),           # writes a file as large as RAM
    pytest.mark.timeout( 450 ),                 # ~3x the 154 s measured on the LibCI JP6 bench (D585 GMSL)
]

STARTS = 20              # before the fix 24-66% of starts failed (4 GB Orin Nano, D585): 20 catch it >99% of the time
FPS = 30
FREE_RAM_LEFT = 0.05     # fill page cache until this fraction of RAM is free
MB = 1 << 20
GB = 1 << 30


def meminfo():
    with open( '/proc/meminfo' ) as f:
        return { line.split( ':' )[0]: int( line.split()[1] ) * 1024 for line in f if line.rstrip().endswith( 'kB' ) }


def fs_type(path):
    """The type of the filesystem that holds path, from the longest matching mount point."""
    path = os.path.realpath( path )
    best, fs = '', ''
    with open( '/proc/self/mounts' ) as f:
        for line in f:
            mount_point, mount_fs = line.split()[1:3]
            mount_point = mount_point.replace( '\\040', ' ' )
            if ( path == mount_point or path.startswith( mount_point.rstrip( '/' ) + '/' ) ) and len( mount_point ) >= len( best ):
                best, fs = mount_point, mount_fs
    return fs


def largest(dev, stream, fmt):
    """The largest profile of the stream at FPS. Index 2 (a second color) is left out. Before the fix, the largest depth +
    RGB8 color failed 12-33 of 50 starts, while 1280x720 depth + YUYV color passed: keep the selection."""
    found = [p.as_video_stream_profile() for s in dev.query_sensors() for p in s.get_stream_profiles()
             if p.stream_type() == stream and p.format() == fmt and p.fps() == FPS and p.stream_index() <= 1]
    return max( found, key=lambda v: v.width() * v.height(), default=None )


def is_zero_copy(ctx, cfg):
    """True if depth frames are GPU-mapped capture buffers. Converted frames (color) are GPU-mapped either way."""
    pipe = rs.pipeline( ctx )
    pipe.start( cfg )
    try:
        frames = pipe.wait_for_frames()
        gpu_data = ( frames.get_depth_frame() or frames[0] ).get_gpu_data_or_upload()
        return gpu_data is not None and not gpu_data[1]   # (device address, copied)
    finally:
        pipe.stop()


@pytest.fixture
def full_page_cache(tmp_path):
    """Writes a file until page cache leaves only FREE_RAM_LEFT of RAM free. The file is unlinked from the start, so
    the disk space is freed however the process ends."""
    mem = meminfo()
    if not mem.get( 'CmaTotal' ):
        pytest.skip( "the kernel has no CMA" )
    if fs_type( tmp_path ) in ( 'tmpfs', 'ramfs' ):
        pytest.skip( f"{tmp_path} is in RAM, not on disk" )
    st = os.statvfs( tmp_path )
    if st.f_bavail * st.f_frsize < mem['MemTotal'] + 2 * GB:
        pytest.skip( "not enough disk space to fill the page cache" )

    chunk = os.urandom( 64 * MB )
    written = 0
    with tempfile.TemporaryFile( dir=tmp_path, buffering=0 ) as f:
        while meminfo()['MemFree'] > mem['MemTotal'] * FREE_RAM_LEFT and written < mem['MemTotal']:
            f.write( chunk )
            os.fsync( f.fileno() )
            written += len( chunk )
        del chunk
        mem = meminfo()
        log.info( f"wrote {written // MB} MB: MemFree {mem['MemFree'] // MB} MB, Cached {mem['Cached'] // MB} MB, "
                  f"CmaFree {mem['CmaFree'] // MB} of {mem['CmaTotal'] // MB} MB" )
        yield


def test_gmsl_starts_with_full_ram(test_device, request):
    dev, ctx = test_device
    profiles = [p for p in ( largest( dev, rs.stream.depth, rs.format.z16 ),
                             largest( dev, rs.stream.color, rs.format.rgb8 ) ) if p]
    if not profiles:
        pytest.skip( "no depth Z16 or color RGB8 profile" )
    log.info( f"streams: {profiles}" )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    for p in profiles:
        cfg.enable_stream( p.stream_type(), p.stream_index(), p.width(), p.height(), p.format(), p.fps() )
    if not is_zero_copy( ctx, cfg ):
        pytest.skip( "zero-copy is not active on this build/platform" )
    request.getfixturevalue( 'full_page_cache' )   # only after the cheap skips

    failed = {}
    for i in range( STARTS ):
        pipe = rs.pipeline( ctx )
        try:
            pipe.start( cfg )
        except RuntimeError as e:
            failed.setdefault( str( e ), [] ).append( i )
            continue
        try:
            pipe.wait_for_frames()
        except RuntimeError as e:
            failed.setdefault( f"no frames: {e}", [] ).append( i )
        try:
            pipe.stop()
        except RuntimeError as e:
            failed.setdefault( f"stop: {e}", [] ).append( i )
        if i % 10 == 9:
            log.info( f"{i + 1} starts, {sum( map( len, failed.values() ) )} failed" )
    assert not failed, f"{sum( map( len, failed.values() ) )} of {STARTS} starts failed: {failed}"
