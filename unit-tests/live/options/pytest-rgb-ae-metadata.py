# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import logging
import pyrealsense2 as rs
import pyrsutils as rsutils
import pytest
from rspy.pytest.device_helpers import is_d585_on_gmsl, require_min_fw_version

log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D500*"),
    pytest.mark.context("nightly"),
]


def ae_metadata_after(pipe, skip=5, tries=10):
    """AE metadata of the first color frame that carries it, after skipping a few frames; None if none of `tries` does.
    Over DDS a frame whose metadata comes late is delivered without it, so one missing frame is not a failure."""
    for _ in range(skip):
        pipe.wait_for_frames()
    for i in range(tries):
        frame = pipe.wait_for_frames().first_or_default(rs.stream.color)  # dual RGB colors have index 1 and 2
        if frame.supports_frame_metadata(rs.frame_metadata_value.auto_exposure):
            if i:
                log.warning(f"{i} color frame(s) without auto_exposure metadata before #{frame.get_frame_number()}")
            return frame.get_frame_metadata(rs.frame_metadata_value.auto_exposure)
    return None


@pytest.mark.known_issue("RSDEV-17766", device="D555", device_type="DDS",
                          reason="color frames sometimes get no metadata for a whole session")
def test_rgb_ae_metadata(test_device):
    dev, ctx = test_device
    sensor = next(s for s in dev.sensors
                  if any(p.stream_type() == rs.stream.color for p in s.profiles))

    ae = rs.option.enable_auto_exposure
    if "Dual RGB" in dev.get_info(rs.camera_info.name):  # colors stream from the depth sensor, whose enable_auto_exposure is the depth AE
        ae = rs.option.dual_rgb_enable_auto_exposure
        if is_d585_on_gmsl(dev):  # older FW reports AE off in the color metadata over GMSL
            require_min_fw_version(dev, rsutils.version(7, 62, 0, 0), "RGB AE state in the dual RGB color metadata over GMSL")

    cfg = rs.config()
    # On hubless multi-device rigs (e.g. Jetson with D457 + D436) the context sees every
    # connected device; without enable_device(sn) the pipeline picks the first match.
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    cfg.enable_stream(rs.stream.color)
    pipe = rs.pipeline(ctx)
    pipe.start(cfg)
    try:
        sensor.set_option(ae, True)
        assert ae_metadata_after(pipe) == 1

        sensor.set_option(ae, False)
        assert ae_metadata_after(pipe) == 0
    finally:
        pipe.stop()
