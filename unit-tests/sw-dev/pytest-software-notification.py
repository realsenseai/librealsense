# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import threading

import pyrealsense2 as rs


def test_software_notification_preserves_strings():
    device = rs.software_device()
    sensor = device.add_sensor("SoftwareSensor")
    received = []
    received_event = threading.Event()

    def on_notification(notification):
        received.append(notification)
        received_event.set()

    sensor.set_notifications_callback(on_notification)

    description = "software notification description"
    serialized_data = '{"event":"software_test","value":42}'
    notification = rs.software_notification()
    notification.category = rs.notification_category.hardware_event
    notification.type = 7
    notification.severity = rs.log_severity.warn
    notification.description = description
    notification.serialized_data = serialized_data

    assert notification.description == description
    assert notification.serialized_data == serialized_data

    sensor.on_notification(notification)
    assert received_event.wait(3)
    got = received[0]
    assert got.get_category() == rs.notification_category.hardware_event
    assert got.get_severity() == rs.log_severity.warn
    assert got.get_description() == description
    assert got.serialized_data == serialized_data
