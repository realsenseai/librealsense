# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
A device("D400*") test runs on the first camera rspy.devices.by_spec() yields. That order must not depend on how the
cameras enumerated or on Python's per-process string hashing, or the test moves between cameras from night to night.
No cameras or pyrealsense2 required -- rspy.devices module state is mocked.
"""

import os
import subprocess
import sys
import types

import pytest

from rspy import devices


def fake(sn, name, product_line):
    return types.SimpleNamespace(serial_number=sn, name=name, product_line=product_line)


CAMERAS = [fake('934222071330', 'D435', 'D400'), fake('207322251068', 'D455', 'D400'),
           fake('541522320025', 'D585 Prototype', 'D500'), fake('123622270477', 'D405', 'D400')]


@pytest.mark.parametrize("order", [CAMERAS, CAMERAS[::-1]])
@pytest.mark.parametrize("spec", ["D400*", "D4", "D405"])
def test_by_spec_order_is_sorted(monkeypatch, order, spec):
    monkeypatch.setattr(devices, '_device_by_sn', {d.serial_number: d for d in order})
    sns = list(devices.by_spec(spec, []))
    assert sns == sorted(sns) and sns


def test_first_pick_survives_hash_seed():
    """The first D400* serial is the same under different PYTHONHASHSEED values (a set alone would vary)."""
    code = ("import types; from rspy import devices; "
            "devices._device_by_sn = {sn: types.SimpleNamespace(serial_number=sn, name='D435', product_line='D400') "
            "for sn in ['934222071330', '207322251068', '123622270477', '727212070191']}; "
            "print(next(devices.by_spec('D400*', [])))")
    picks = {subprocess.run([sys.executable, '-c', code], env=dict(os.environ, PYTHONHASHSEED=seed, PYTHONPATH=os.pathsep.join(sys.path)),
                            capture_output=True, text=True, check=True).stdout.split()[-1] for seed in ('1', '2', '3', '4')}
    assert picks == {'123622270477'}
