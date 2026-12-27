# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
import pyrsutils as rsutils
from imu_sensitivity_helpers import D400_ACCEL_SENSITIVITY_MIN_FW
import logging
log = logging.getLogger(__name__)

# Separate from the levels test, which is skipped below the minimum FW
pytestmark = [
    pytest.mark.device_each("D435I", "D436", "D455", "D430I", "D457"),
]


def test_accel_sensitivity_advertised_only_when_supported(test_device):
    dev, _ = test_device
    fw = rsutils.version(dev.get_info(rs.camera_info.firmware_version))
    expected = "D457" not in dev.get_info(rs.camera_info.name) and fw >= rsutils.version(D400_ACCEL_SENSITIVITY_MIN_FW)

    assert dev.first_motion_sensor().supports(rs.option.accel_sensitivity) == expected, f"FW {fw}"
