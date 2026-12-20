# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# The D535 Passive is a dual-RGB camera without a laser: it offers none of the laser controls, nor the Passive Depth
# mode that turns the laser off, nor the 2C/3C switch. Its 60 FPS depth + color is covered by pytest-dual-color-fps-limits.

import pytest
import pyrealsense2 as rs
from pytest_check import check

pytestmark = [
    pytest.mark.device_each("D535 Passive"),
]

ABSENT_OPTIONS = [rs.option.emitter_enabled, rs.option.laser_power, rs.option.emitter_always_on, rs.option.emitter_on_off,
                  rs.option.projector_temperature, rs.option.passive_depth_mode, rs.option.sensors_config_mode]


def test_no_laser_options(test_device):
    dev, _ = test_device
    for option in ABSENT_OPTIONS:
        check.is_false(dev.first_depth_sensor().supports(option), f"{option} is offered on the D535 Passive")
