# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import threading
import time

import pyrealsense2 as rs
import sw_exit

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
    sw_exit.run_exit_child(__file__)


def _run_exit_child():
    ctx, playback, sensors = _open_playback()
    stopped = threading.Event()

    def on_status(status):
        if status == rs.playback_status.stopped:
            stopped.set()
            for _ in range(200):  # keep taking the GIL while Python exits
                time.sleep(0.001)

    playback.set_status_changed_callback(on_status)
    for sensor in sensors:
        sensor.start(lambda frame: None)
    # Exit inside the last callback, once the file has been read to its end
    assert stopped.wait(10)
    return ctx, playback, sensors


if __name__ == "__main__":
    _alive = _run_exit_child()
