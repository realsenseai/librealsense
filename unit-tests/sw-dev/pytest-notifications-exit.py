# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# Python exiting while notifications arrive used to abort the process
# ("FATAL: exception not rethrown"). Each run is a child process that exits with the callback registered.

import os
import subprocess
import sys

import pyrealsense2 as rs

RUNS = 5


def test_exit_with_notifications_callback():
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join([os.path.dirname(rs.__file__)] + [p for p in sys.path if p])
    for i in range(RUNS):
        child = subprocess.run(
            [sys.executable, os.path.abspath(__file__), "--child"],
            env=env,
            timeout=20,
            capture_output=True,
            text=True,
        )
        assert child.returncode == 0, f"run {i}: exit code {child.returncode}\n{child.stdout}{child.stderr}"


def _run_child():
    import atexit

    device = rs.software_device()
    sensor = device.add_sensor("NotificationsSensor")
    received = []

    def on_notification(notification):
        received.append(notification.get_description())

    sensor.set_notifications_callback(on_notification)

    notification = rs.software_notification()
    notification.category = rs.notification_category.hardware_event
    notification.type = 7
    notification.severity = rs.log_severity.warn
    notification.description = "notification"
    notification.serialized_data = "{}"

    def raise_notifications():
        for _ in range(200):
            sensor.on_notification(notification)

    atexit.register(raise_notifications)
    return device, sensor, received


if __name__ == "__main__":
    _alive = _run_child()
