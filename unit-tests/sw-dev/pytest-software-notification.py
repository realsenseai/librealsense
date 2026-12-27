# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import os
import subprocess
import sys
import threading

import pyrealsense2 as rs

RUNS = 5


def _software_sensor_with_notifications_callback():
    device = rs.software_device()
    sensor = device.add_sensor("SoftwareSensor")
    received = []
    received_event = threading.Event()

    def on_notification(notification):
        received.append(notification)
        received_event.set()

    sensor.set_notifications_callback(on_notification)
    return device, sensor, received, received_event


def _software_notification(description, serialized_data):
    notification = rs.software_notification()
    notification.category = rs.notification_category.hardware_event
    notification.type = 7
    notification.severity = rs.log_severity.warn
    notification.description = description
    notification.serialized_data = serialized_data
    return notification


def test_software_notification_preserves_strings():
    device, sensor, received, received_event = _software_sensor_with_notifications_callback()

    description = "software notification description"
    serialized_data = '{"event":"software_test","value":42}'
    notification = _software_notification(description, serialized_data)

    assert notification.description == description
    assert notification.serialized_data == serialized_data

    sensor.on_notification(notification)
    assert received_event.wait(3)
    got = received[0]
    assert got.get_category() == rs.notification_category.hardware_event
    assert got.get_severity() == rs.log_severity.warn
    assert got.get_description() == description
    assert got.serialized_data == serialized_data


def test_exit_with_notifications_callback():
    # Python exiting while notifications arrive used to abort the process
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

    device, sensor, received, _ = _software_sensor_with_notifications_callback()
    notification = _software_notification("notification", "{}")

    def raise_notifications():
        for _ in range(200):
            sensor.on_notification(notification)

    atexit.register(raise_notifications)
    return device, sensor, received


if __name__ == "__main__":
    _alive = _run_exit_child()
