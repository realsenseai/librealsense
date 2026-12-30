# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest


@pytest.fixture
def stream(module_device_setup):
    assert module_device_setup != '111', "stream setup reached the D455"


@pytest.mark.device_each("D455")
@pytest.mark.device_each("D435")
@pytest.mark.known_issue("RSDEV-1", device="D455", run=False, reason="gets stuck")
def test_not_run_on_the_known_issue_camera(module_device_setup, stream):
    assert module_device_setup == '222'
