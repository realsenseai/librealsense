# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Tests for rspy.pytest.tool_runner.run_tool: tool output reaches the test log."""

import logging
import subprocess
import sys

import pytest

from rspy.pytest.tool_runner import run_tool

LOGGER = 'rspy.pytest.tool_runner'


def _py( out, code='' ):
    """A child that writes `out` as raw bytes (no Windows newline translation), then runs `code`"""
    return [sys.executable, '-c', f"import sys, time; sys.stdout.buffer.write({out!r}); sys.stdout.flush(); {code}"]


def _messages( caplog ):
    return [r.getMessage().strip() for r in caplog.records]


def test_output_logged_and_returned( caplog ):
    caplog.set_level( logging.DEBUG, logger=LOGGER )
    # rs-convert style progress: 'N%\r', then a '\r    \r' eraser
    p = run_tool( _py( b'out\r\n10%\r100%\r\r    \rdone\nlast', 'sys.exit(3)' ), timeout=30 )
    assert p.returncode == 3
    assert p.stdout == 'out\ndone\nlast\n'
    logged = _messages( caplog )
    assert 'out' in logged and 'done' in logged and 'last' in logged and '10%' not in logged
    assert any( 'exited 3 after' in m for m in logged )
    assert p.duration >= 0


def test_progress_kept_in_last_state( caplog ):
    caplog.set_level( logging.DEBUG, logger=LOGGER )
    p = run_tool( _py( b'10%\r50%\r100%\r\n' ), timeout=30 )
    assert p.stdout == '100%\n'


@pytest.mark.parametrize( 'options', [
    dict( text=True ),
    dict( universal_newlines=True ),
    dict( encoding='latin-1' ),
    dict( encoding='utf-16' ),
] )
def test_text_mode_output( caplog, options ):
    caplog.set_level( logging.DEBUG, logger=LOGGER )
    last = 'caf\xe9' if 'encoding' in options else 'done'
    data = ( '10%\r100%\r\n' + last ).encode( options.get( 'encoding', 'utf-8' ) )
    p = run_tool( _py( data ), timeout=30, **options )
    assert p.stdout == f'100%\n{last}\n'
    assert last in _messages( caplog )


def test_failure_output_logged_without_debug( caplog ):
    caplog.set_level( logging.INFO, logger=LOGGER )
    run_tool( _py( b'boom\n', 'sys.exit(1)' ), timeout=30 )
    assert any( m.endswith( 'output:\nboom' ) for m in _messages( caplog ) )


def test_timeout_raises_after_logging_partial_output( caplog ):
    caplog.set_level( logging.DEBUG, logger=LOGGER )
    with pytest.raises( subprocess.TimeoutExpired ):
        run_tool( _py( b'started\n', 'time.sleep(30)' ), timeout=2 )
    logged = _messages( caplog )
    assert 'started' in logged
    assert any( 'was killed after' in m for m in logged )
