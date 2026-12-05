# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import json

import pyrealsense2 as rs
import pytest


pytestmark = [
    pytest.mark.device_each("D555"),
    pytest.mark.device_type_exclude("DDS"),
]


def test_initial_visual_preset_does_not_apply_on_open(test_device):
    dev, _ = test_device
    depth = dev.first_depth_sensor()
    advanced = rs.rs400_advanced_mode(dev)
    option = rs.option.visual_preset
    default = int(rs.rs400_visual_preset.default)

    assert depth.get_option(option) == default
    assert depth.get_option_range(option).default == default
    assert depth.get_option_value_description(option, default) == "Default"

    controls = json.loads(advanced.serialize_json())
    profile = next(p for p in depth.get_stream_profiles()
                   if p.stream_type() == rs.stream.depth and p.format() == rs.format.z16)
    depth.open(profile)
    try:
        assert depth.get_option(option) == default
        assert json.loads(advanced.serialize_json()) == controls
    finally:
        depth.close()
