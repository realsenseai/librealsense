# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2025 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
from pytest_check import check
from rspy.snippets import is_dds_dev
from rspy.pytest.device_helpers import is_d585_on_gmsl
import time
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.extras_type_exclude("GMSL"),   # the USB dual RGB and GMSL dedicated sensor runs cover it
    pytest.mark.device_each("D500*"),
    pytest.mark.device_exclude("D585S"),  # safety owns the projector: no emitter on/off, always on only in service mode
]


def _start_depth_pipe(dev, ctx):
    # Pin the device: the context can hold other cameras, so an unpinned config resolves to
    # whichever device enumerates first and we would stream (and time out on) the wrong one.
    pipe = rs.pipeline(ctx)
    cfg = rs.config()
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.depth)
    pipe.start(cfg)
    return pipe


def test_emitter_on_off_set_get(test_device):
    dev, ctx = test_device
    depth_sensor = dev.first_depth_sensor()

    if not depth_sensor.supports(rs.option.emitter_on_off):
        pytest.skip("Device does not support emitter_on_off option")

    emitter_mode = rs.frame_metadata_value.frame_emitter_mode
    # emitter on/off is a per-frame streaming control; toggle it while streaming
    pipe = _start_depth_pipe(dev, ctx)
    try:
        time.sleep(2)
        pipe.wait_for_frames()

        # ON: the emitter alternates on/off per frame
        if is_d585_on_gmsl(dev):  # D585 GMSL FW drops the first emitter_on_off after a reset unless the emitter is set again
            depth_sensor.set_option(rs.option.emitter_enabled, 1)
        depth_sensor.set_option(rs.option.emitter_on_off, 1)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_on_off), 1.0)
        modes = []
        for _ in range(16):
            depth = pipe.wait_for_frames().get_depth_frame()
            if depth.supports_frame_metadata(emitter_mode):
                modes.append(depth.get_frame_metadata(emitter_mode))
        if len(modes) >= 8:
            # check rate of alterations between laser on and off
            transitions = sum(1 for a, b in zip(modes, modes[1:]) if a != b)
            rate = transitions / (len(modes) - 1)
            check.is_true(rate > 0.6, f"emitter should alternate most frames, got rate {rate:.2f}: {modes}")

        depth_sensor.set_option(rs.option.emitter_on_off, 0)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_on_off), 0.0)
    finally:
        pipe.stop()


def test_emitter_always_on_set_get(test_device):
    dev, _ = test_device
    depth_sensor = dev.first_depth_sensor()

    if not depth_sensor.supports(rs.option.emitter_always_on):
        pytest.skip("Device does not support emitter_always_on option")

    original = depth_sensor.get_option(rs.option.emitter_always_on)
    try:
        depth_sensor.set_option(rs.option.emitter_always_on, 1)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_always_on), 1.0)

        depth_sensor.set_option(rs.option.emitter_always_on, 0)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_always_on), 0.0)
    finally:
        depth_sensor.set_option(rs.option.emitter_always_on, original)


def test_emitter_on_off_blocked_while_always_on(test_device):
    # The two emitter controls contradict each other, so an emitter on/off set is refused while
    # emitter always on is enabled. How it is refused depends on the transport: the native path
    # wraps the option in a gated_option that silently drops the set, while over DDS the firmware
    # rejects it and the error surfaces. Either way the value must stay off.
    dev, ctx = test_device
    depth_sensor = dev.first_depth_sensor()

    if not depth_sensor.supports(rs.option.emitter_on_off) or not depth_sensor.supports(rs.option.emitter_always_on):
        pytest.skip("Device does not support both emitter options")

    original_always_on = depth_sensor.get_option(rs.option.emitter_always_on)
    original_on_off = depth_sensor.get_option(rs.option.emitter_on_off)
    # the on/off query reports the sub preset the firmware is running, so it only answers while streaming
    pipe = _start_depth_pipe(dev, ctx)
    try:
        time.sleep(2)
        pipe.wait_for_frames()

        depth_sensor.set_option(rs.option.emitter_on_off, 0)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        depth_sensor.set_option(rs.option.emitter_always_on, 1)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set

        if is_dds_dev(dev):
            # no gated_option over DDS: the firmware itself rejects the contradictory value
            with pytest.raises(RuntimeError, match="Option value error"):
                depth_sensor.set_option(rs.option.emitter_on_off, 1)
        else:
            # the native path drops the set inside gated_option, without raising
            depth_sensor.set_option(rs.option.emitter_on_off, 1)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_on_off), 0.0)

        # with always on back off, the same set goes through
        depth_sensor.set_option(rs.option.emitter_always_on, 0)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        depth_sensor.set_option(rs.option.emitter_on_off, 1)
        time.sleep(0.1)  # laser/emitter is physical: let it settle before the next read/set
        check.equal(depth_sensor.get_option(rs.option.emitter_on_off), 1.0)
    finally:
        # emitter on/off 0 is accepted whatever emitter always on is, so clearing it first makes
        # the restore safe from either entry state; any other order can hit the interlock
        depth_sensor.set_option(rs.option.emitter_on_off, 0)
        depth_sensor.set_option(rs.option.emitter_always_on, original_always_on)
        depth_sensor.set_option(rs.option.emitter_on_off, original_on_off)
        pipe.stop()
