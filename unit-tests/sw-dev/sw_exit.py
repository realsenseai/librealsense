# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import subprocess
import sys

import pyrealsense2 as rs

RUNS = 5


def run_exit_child(script):
    env = dict(
        os.environ,
        PYTHONPATH=os.pathsep.join([os.path.dirname(rs.__file__)] + [p for p in sys.path if p]),
    )
    for i in range(RUNS):
        child = subprocess.run(
            [sys.executable, os.path.abspath(script), "--exit-child"],
            env=env,
            timeout=20,
            capture_output=True,
            text=True,
        )
        assert child.returncode == 0, f"run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}"
