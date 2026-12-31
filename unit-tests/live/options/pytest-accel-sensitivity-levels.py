# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import math
import pytest
import platform
import pyrealsense2 as rs
from imu_sensitivity_helpers import restore_sensitivity, D400_ACCEL_SENSITIVITY_MIN_FW
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.extras_type_exclude("GMSL"),   # the USB dual RGB and GMSL dedicated sensor runs cover it
    pytest.mark.device_each("D435I", "D436", "D455", "D430I", "D500*"),
    pytest.mark.device_exclude("D585S"),  # no accel range control on the safety SKU
    pytest.mark.device_type_exclude("DDS"),  # USB/GMSL-focused: DDS advertises the option through a separate transport
    pytest.mark.requires(fw={"D400*": D400_ACCEL_SENSITIVITY_MIN_FW, "D500*": "7.59.46582.16434"}),
]

GRAVITY = 9.80665  # m/s^2, ~1000 mg
GRAVITY_TOLERANCE = 0.5
FRAMES_TO_CHECK = 20
FRAMES_TO_SKIP = 3  # on BMI055 the first 1-3 accel samples after an IMU restart can be far off, at any level

LABELS = ["+/-3g", "+/-6g", "+/-12g", "+/-24g"]
D400_BMI_055_085_LABELS = ["+/-2g", "+/-4g", "+/-8g", "+/-16g"]


@pytest.fixture(autouse=True)
def restore_fw_sensitivity(test_device):
    dev, ctx = test_device
    ms = dev.first_motion_sensor()
    if dev.get_info(rs.camera_info.connection_type) == "GMSL" and not ms.supports(rs.option.accel_sensitivity):
        pytest.skip("the MIPI driver has no accel range control")
    original = {rs.option.accel_sensitivity: ms.get_option(rs.option.accel_sensitivity)}
    yield
    restore_sensitivity(dev, ctx, original)


def test_accel_sensitivity_labels_match_imu(test_device):
    dev, _ = test_device
    ms = dev.first_motion_sensor()
    imu_type = dev.get_info(rs.camera_info.imu_type)
    is_d400 = dev.get_info(rs.camera_info.product_line) == "D400"
    expected = D400_BMI_055_085_LABELS if is_d400 and imu_type in ("BMI055", "BMI085") else LABELS

    labels = [ms.get_option_value_description(rs.option.accel_sensitivity, float(v)) for v in range(len(expected))]
    assert labels == expected, f"IMU type {imu_type}"


def test_accel_sensitivity_range(test_device):
    dev, _ = test_device
    ms = dev.first_motion_sensor()
    r = ms.get_option_range(rs.option.accel_sensitivity)
    assert (r.min, r.max, r.step) == (0, len(LABELS) - 1, 1)
    if dev.get_info(rs.camera_info.product_line) == "D400":
        assert r.default == 1

    before = ms.get_option(rs.option.accel_sensitivity)
    for invalid in (r.max + 1, 1.5):
        with pytest.raises(RuntimeError):
            ms.set_option(rs.option.accel_sensitivity, invalid)
    assert ms.get_option(rs.option.accel_sensitivity) == before


def test_accel_sensitivity_all_levels(test_device):
    dev, ctx = test_device
    motion_sensor = dev.first_motion_sensor()

    for value in range(len(rs.accel_sensitivity.__members__)):
        expected = float(value)
        motion_sensor.set_option(rs.option.accel_sensitivity, expected)
        assert motion_sensor.get_option(rs.option.accel_sensitivity) == expected, f"level {value}: readback before streaming"

        pipe = rs.pipeline(ctx)
        pipe.set_device(dev)
        cfg = rs.config()
        cfg.enable_stream(rs.stream.accel)
        cfg.enable_stream(rs.stream.gyro)

        started = False
        try:
            profile = pipe.start(cfg)
            started = True
            sensor = profile.get_device().first_motion_sensor()
            assert sensor.get_option(rs.option.accel_sensitivity) == expected, f"level {value}: readback while streaming"
            with pytest.raises(RuntimeError, match="is open"):  # the range can't change while the sensor is open
                sensor.set_option(rs.option.accel_sensitivity, expected)

            # The level selects the saturation point only: a unit at rest reads ~1g at every level
            received = 0
            while received < FRAMES_TO_SKIP + FRAMES_TO_CHECK:
                for frame in pipe.wait_for_frames():
                    if frame.get_profile().stream_type() != rs.stream.accel:
                        continue
                    received += 1
                    if received <= FRAMES_TO_SKIP:
                        continue
                    a = frame.as_motion_frame().get_motion_data()
                    magnitude = math.sqrt(a.x ** 2 + a.y ** 2 + a.z ** 2)
                    assert abs(magnitude - GRAVITY) < GRAVITY_TOLERANCE, \
                        f"level {value}: accel magnitude {magnitude} m/s^2, expected ~{GRAVITY} (unit must be at rest)"

            # D400 FW writes the level to the IMU chip when accel starts, and reports another one if the chip refused it
            assert sensor.get_option(rs.option.accel_sensitivity) == expected, f"level {value}: readback after accel samples"
        finally:
            if started:
                pipe.stop()
