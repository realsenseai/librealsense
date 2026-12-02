# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2024 RealSense, Inc. All Rights Reserved.

import pytest
from rspy import repo
from rspy.pytest.tool_runner import run_tool
from rspy.snippets import is_dds_dev

pytestmark = [
    pytest.mark.extras_type_exclude("GMSL"),   # the USB dual RGB and GMSL dedicated sensor runs cover it
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D500*"),
    pytest.mark.context("nightly"),
]


def test_rs_enumerate_devices(test_device):
    dev, _ = test_device
    rs_enumerate_devices = repo.find_built_exe('tools/enumerate-devices', 'rs-enumerate-devices')
    assert rs_enumerate_devices, "rs-enumerate-devices not found"

    is_dds = is_dds_dev(dev)
    run_time_threshold = 5 if is_dds else 2  # currently, DDS devices take longer time to complete rs_enumerate_devices
    cmd = [rs_enumerate_devices]
    if not is_dds:
        cmd.append("--no-eth")
    p = run_tool(cmd, timeout=10)
    assert p.returncode == 0
    assert p.duration < run_time_threshold, \
        f"Time elapsed too high! {p.duration} > {run_time_threshold}"
