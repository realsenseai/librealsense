# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs

BOOT_PRIORITY = rs.option.boot_priority
GMSL_FIRST = 0
USB_FIRST = 1

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),
    pytest.mark.device_exclude("Dual RGB"),
    pytest.mark.device_type_exclude("DDS"),
    pytest.mark.requires(option=BOOT_PRIORITY),
]


def test_boot_priority_set_get(test_device):
    device, _ = test_device
    depth = device.first_depth_sensor()
    option_range = depth.get_option_range(BOOT_PRIORITY)
    assert (option_range.min, option_range.max, option_range.step) == (GMSL_FIRST, USB_FIRST, 1)
    assert depth.get_option_value_description(BOOT_PRIORITY, GMSL_FIRST) == "GMSL First"
    assert depth.get_option_value_description(BOOT_PRIORITY, USB_FIRST) == "USB First"
    original = depth.get_option(BOOT_PRIORITY)
    assert original in (GMSL_FIRST, USB_FIRST)
    try:
        for value in (GMSL_FIRST, USB_FIRST):
            depth.set_option(BOOT_PRIORITY, value)
            assert depth.get_option(BOOT_PRIORITY) == value
    finally:
        depth.set_option(BOOT_PRIORITY, original)
        assert depth.get_option(BOOT_PRIORITY) == original
