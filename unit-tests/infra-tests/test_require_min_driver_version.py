# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
Tests for rspy/pytest/device_helpers.py (require_min_driver_version).

No cameras or pyrealsense2 required -- the SDK modules and the device are mocked:
- Driver older than the minimum: the test is skipped, with the versions in the message
- Driver equal to or newer than the minimum: nothing happens
- Driver version not reported: the test is skipped
"""

import sys
import types
import functools
import pytest
from unittest.mock import MagicMock
from rspy.pytest.device_helpers import require_min_driver_version

MIPI_DRIVER_VERSION = 'mipi_driver_version'


@functools.total_ordering
class FakeVersion:
    """The part of pyrsutils.version the helper uses: construction from text, ordering and printing."""
    def __init__(self, text):
        self._parts = tuple(int(p) for p in text.split('.'))

    def __eq__(self, other):
        return self._parts == other._parts

    def __lt__(self, other):
        return self._parts < other._parts

    def __str__(self):
        return '.'.join(str(p) for p in self._parts)


@pytest.fixture(autouse=True)
def fake_sdk_modules(monkeypatch):
    rs = types.SimpleNamespace(camera_info=types.SimpleNamespace(mipi_driver_version=MIPI_DRIVER_VERSION))
    monkeypatch.setitem(sys.modules, 'pyrealsense2', rs)
    monkeypatch.setitem(sys.modules, 'pyrsutils', types.SimpleNamespace(version=FakeVersion))


def mock_device(driver_version):
    """A device that reports the given MIPI driver version, or none when driver_version is None."""
    dev = MagicMock()
    dev.supports.side_effect = lambda info: info == MIPI_DRIVER_VERSION and driver_version is not None
    dev.get_info.return_value = driver_version
    return dev


MIN_DRIVER = FakeVersion("1.0.8.19")


def test_driver_too_old_is_skipped():
    with pytest.raises(pytest.skip.Exception, match=r"1\.0\.8\.18 does not meet minimum >= 1\.0\.8\.19 \(a feature\)"):
        require_min_driver_version(mock_device("1.0.8.18"), MIN_DRIVER, "a feature")


@pytest.mark.parametrize("version", ["1.0.8.19", "1.0.9.1"])
def test_driver_at_or_above_minimum_passes(version):
    require_min_driver_version(mock_device(version), MIN_DRIVER, "a feature")


def test_unknown_driver_version_is_skipped():
    with pytest.raises(pytest.skip.Exception, match="MIPI driver version unknown"):
        require_min_driver_version(mock_device(None), MIN_DRIVER, "a feature")
