# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pyrealsense2 as rs


def test_notification_get_serialized_data():
    notification = rs.notification()
    data = notification.get_serialized_data()

    assert isinstance(data, str)
    assert data == notification.serialized_data
