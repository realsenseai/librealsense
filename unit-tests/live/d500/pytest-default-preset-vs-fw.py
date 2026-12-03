# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import json
import pytest
import pyrealsense2 as rs
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D500*"),
    pytest.mark.device_exclude("D555"),  # D555 uses the D450 default preset
]


def test_sdk_default_preset_matches_fw_boot_values(test_device_wrapped):
    """The SDK Default preset (default_585S in presets.cpp) must hold the values the FW boots with"""
    dev, ctx = test_device_wrapped  # first test in the file: freshly power-cycled camera
    am_dev = rs.rs400_advanced_mode(dev)
    fw_values = json.loads(am_dev.serialize_json())['parameters']
    dev.first_depth_sensor().set_option(rs.option.visual_preset, int(rs.rs400_visual_preset.default))
    sdk_values = json.loads(am_dev.serialize_json())['parameters']
    log.info(f"FW boot values: {fw_values}")
    mismatches = {k: (fw_values.get(k), sdk_values.get(k)) for k in fw_values.keys() | sdk_values.keys()
                  if fw_values.get(k) != sdk_values.get(k)}
    assert not mismatches, f"(FW boot, SDK Default preset) mismatches: {mismatches}"
