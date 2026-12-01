# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Tests for rspy.pytest.tool_runner.run_tool: tool output reaches the test log."""

import logging
import sys

from rspy.pytest.tool_runner import run_tool


def _py( code ):
    return [sys.executable, '-c', code]


def test_output_logged_and_returned( caplog ):
    caplog.set_level( logging.DEBUG, logger='rspy.pytest.tool_runner' )
    code = "import sys; sys.stdout.write('out\\r\\nprogress: 1%\\rprogress: 100%\\n'); sys.stderr.write('err\\n'); sys.exit(3)"
    p = run_tool( _py( code ), timeout=30 )
    assert p.returncode == 3
    assert 'out\n' in p.stdout and 'err' in p.stdout
    logged = [r.getMessage().strip() for r in caplog.records]
    assert 'out' in logged and 'err' in logged
    assert 'progress: 100%' in logged and 'progress: 1%' not in logged


def test_timeout_kills_and_logs_partial_output( caplog ):
    caplog.set_level( logging.DEBUG, logger='rspy.pytest.tool_runner' )
    code = "import sys, time; print('started'); sys.stdout.flush(); time.sleep(30)"
    p = run_tool( _py( code ), timeout=2 )
    assert p.returncode == -1
    assert 'started' in [r.getMessage().strip() for r in caplog.records]
