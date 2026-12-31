# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Run an SDK tool (rs-fw-update, rs-enumerate-devices, ...) with its console output in the test log."""

import io
import logging
import os
import subprocess
import threading
import time

log = logging.getLogger(__name__)


def run_tool( cmd, timeout, **kwargs ):
    """
    Run `cmd` with stdout+stderr captured. Each output line is logged at debug level as it arrives,
    so it stays in the log even if the test is killed mid-run. Returns a CompletedProcess with the
    output as text in `stdout` and the tool's run time in `duration`. A tool that runs past `timeout`
    is killed and TimeoutExpired is raised, as with subprocess.run. Output is always text;
    encoding and errors configure the reader. Other kwargs except text and universal_newlines go to Popen.
    """
    name = os.path.basename( cmd[0] )
    log.debug( f'running: {cmd}' )
    lines = []

    def read( pipe ):
        for line in pipe:
            # progress is redrawn with '\r': keep each line's last non-blank state
            states = [s for s in line.rstrip( '\r\n' ).split( '\r' ) if s.strip()]
            if states:
                lines.append( states[-1] )
                log.debug( f'    {states[-1]}' )

    encoding = kwargs.pop( 'encoding', None ) or 'utf-8'
    errors = kwargs.pop( 'errors', None ) or 'replace'
    kwargs.pop( 'text', None )
    kwargs.pop( 'universal_newlines', None )
    start = time.monotonic()
    p = subprocess.Popen( cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kwargs )
    # Decode before splitting lines, preserving carriage returns within progress updates.
    output = io.TextIOWrapper( p.stdout, encoding=encoding, errors=errors, newline='\n' )
    reader = threading.Thread( target=read, args=( output, ), daemon=True )
    reader.start()
    rc = None
    try:
        rc = p.wait( timeout )
    finally:
        if rc is None:  # timeout, or the test was interrupted
            p.kill()
            p.wait()
        duration = time.monotonic() - start
        reader.join( 5 )
        log.info( f'{name} {"was killed" if rc is None else f"exited {rc}"} after {duration:.1f}s' )
        if rc != 0 and lines and not log.isEnabledFor( logging.DEBUG ):
            log.info( f'{name} output:\n' + '\n'.join( lines ) )
    result = subprocess.CompletedProcess( cmd, rc, ''.join( line + '\n' for line in lines ) )
    result.duration = duration
    return result
