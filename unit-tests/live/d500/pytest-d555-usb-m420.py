# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs


def color_modes(device, fmt):
    return {(p.as_video_stream_profile().width(), p.as_video_stream_profile().height(), p.fps())
            for p in device.first_color_sensor().profiles if p.format() == fmt}


@pytest.mark.device_each("D555")
def test_usb_m420_profiles(test_device):
    """Every native USB M420 mode must also be available as RGB8, including modes absent from YUYV."""
    device, _ = test_device
    serial = device.get_info(rs.camera_info.serial_number)
    raw = rs.context({"dds": {"enabled": False}, "format-conversion": "raw"})
    usb = next((d for d in raw.devices if d.get_info(rs.camera_info.serial_number) == serial), None)
    if usb is None:
        pytest.skip("Requires a D555 connected over USB")
    modes = color_modes(usb, rs.format.m420)
    if not modes:
        pytest.skip("USB backend does not advertise M420")
    assert modes <= color_modes(device, rs.format.m420)
    assert modes <= color_modes(device, rs.format.rgb8)
