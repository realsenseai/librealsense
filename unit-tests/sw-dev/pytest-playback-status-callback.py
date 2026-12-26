# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import subprocess
import sys
import threading

import pyrealsense2 as rs

RUNS = 5
BAG = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "resources", "single_depth_color_640x480.bag"))


def _open_playback():
    ctx = rs.context()
    device = ctx.load_device(BAG)
    playback = rs.playback(device)
    playback.set_real_time(False)
    sensors = playback.query_sensors()
    for sensor in sensors:
        sensor.open(sensor.get_stream_profiles())
    return ctx, playback, sensors


def test_playback_status_callback_receives_statuses():
    ctx, playback, sensors = _open_playback()
    statuses = []
    stopped = threading.Event()

    def on_status(status):
        statuses.append(status)
        if status == rs.playback_status.stopped:
            stopped.set()

    playback.set_status_changed_callback(on_status)
    for sensor in sensors:
        sensor.start(lambda frame: None)

    assert stopped.wait(5), statuses
    assert rs.playback_status.playing in statuses
    assert statuses[-1] == rs.playback_status.stopped


def test_exit_with_playback_status_callback():
    # Python exiting while playback status callbacks arrive used to abort the process
    # ("FATAL: exception not rethrown"). Each run exits with the callback registered.
    env = dict(
        os.environ,
        PYTHONPATH=os.pathsep.join([os.path.dirname(rs.__file__)] + [p for p in sys.path if p]),
    )
    for i in range(RUNS):
        child = subprocess.run(
            [sys.executable, os.path.abspath(__file__), "--exit-child"],
            env=env,
            timeout=20,
            capture_output=True,
            text=True,
        )
        assert child.returncode == 0, f"run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}"


def _run_exit_child():
    import atexit

    ctx, playback, sensors = _open_playback()

    def on_status(status):
        pass

    playback.set_status_changed_callback(on_status)

    def start_playback():
        for sensor in sensors:
            sensor.start(lambda frame: None)

    atexit.register(start_playback)
    return ctx, playback, sensors


if __name__ == "__main__":
    _alive = _run_exit_child()
