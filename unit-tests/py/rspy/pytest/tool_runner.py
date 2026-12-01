# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Run an SDK tool (rs-fw-update, rs-enumerate-devices, ...) with its console output in the test log."""

import logging
import subprocess

log = logging.getLogger(__name__)


def run_tool( cmd, timeout, **kwargs ):
    """
    Run `cmd` with stdout+stderr captured, log each output line at debug level and return a
    CompletedProcess with the output as text in `stdout`. A child that runs past `timeout` is
    killed and gets returncode -1. Other kwargs (cwd, env, ...) go to subprocess.run.
    """
    log.debug( f'running: {cmd}' )
    try:
        p = subprocess.run( cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout, **kwargs )
        output, returncode = p.stdout, p.returncode
    except subprocess.TimeoutExpired as e:
        output, returncode = e.output, -1
        log.error( f'{cmd[0]} did not exit within {timeout} seconds; killed it' )
    output = ( output or b'' ).decode( errors='replace' ).replace( '\r\n', '\n' )
    for line in output.split( '\n' ):
        line = line.rsplit( '\r', 1 )[-1]  # progress is redrawn with '\r': keep its last state
        if line.strip():
            log.debug( f'    {line}' )
    return subprocess.CompletedProcess( cmd, returncode, output )
