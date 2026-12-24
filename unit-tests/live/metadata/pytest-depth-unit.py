# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import time
import pytest
import numpy as np
import pyrealsense2 as rs
import pyrsutils as rsutils
from rspy.pytest.device_helpers import require_min_fw_version
from pytest_check import check
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device("D400*"),
    pytest.mark.device_each("D500*"),
]


def require_dds_depth_units(dev):
    # Older DDS FW reports neither a depth-units option nor depth-units metadata
    if dev.get_info(rs.camera_info.connection_type) == "DDS":
        require_min_fw_version(dev, rsutils.version(7, 59, 46941, 17304), "DDS depth units")


def start_depth(dev, ctx):
    pipeline = rs.pipeline(ctx)
    cfg = rs.config()
    # On hubless multi-device rigs (e.g. Jetson with D457 + D436) the context sees every
    # connected device; without enable_device(sn) the pipeline picks the first match.
    cfg.enable_device(dev.get_info(rs.camera_info.serial_number))
    # Depth-only: the test validates depth units, and a default config would also wait on
    # color/IMU streams, failing the test if any unrelated stream doesn't deliver.
    cfg.enable_stream(rs.stream.depth)
    pipeline.start(cfg)
    return pipeline


def test_depth_units_metadata(test_device):
    """Get metadata depth units value and make sure it's non zero and equal to the depth sensor matching option value"""
    dev, ctx = test_device
    require_dds_depth_units(dev)

    pipeline = start_depth(dev, ctx)
    try:
        depth_units_from_metadata = pipeline.wait_for_frames().get_depth_frame().get_units()
        ds = pipeline.get_active_profile().get_device().first_depth_sensor()
    finally:
        pipeline.stop()
    check.is_true(depth_units_from_metadata > 0, "Depth units from metadata should be non-zero")

    assert ds.supports(rs.option.depth_units), "Depth sensor should support depth_units option"
    check.equal(ds.get_option(rs.option.depth_units), depth_units_from_metadata,
        f"Depth units option ({ds.get_option(rs.option.depth_units)}) should match metadata ({depth_units_from_metadata})")


@pytest.fixture
def restore_depth_table(test_device_wrapped):
    am = rs.rs400_advanced_mode(test_device_wrapped[0])
    original = am.get_depth_table()
    yield
    am.set_depth_table(original)


@pytest.mark.device_type("GMSL")
@pytest.mark.device_exclude("Dual RGB")
def test_d585_gmsl_rgb_depth_units_on_reopen(test_device_wrapped, request):
    dev, ctx = test_device_wrapped
    if (dev.get_info(rs.camera_info.product_id) != "0C08"
            or dev.get_info(rs.camera_info.connection_type) != "GMSL"):
        pytest.skip("requires D585 3C GMSL")

    request.getfixturevalue("restore_depth_table")
    advanced = rs.rs400_advanced_mode(dev)
    config = rs.config()
    config.enable_device(dev.get_info(rs.camera_info.serial_number))
    config.enable_stream(rs.stream.color, 424, 240, rs.format.nv12, 30)
    config.enable_stream(rs.stream.depth, 1280, 720, rs.format.z16, 60)
    pipeline = rs.pipeline(ctx)
    pipeline.set_device(dev)
    for units in (2000, 500):
        table = advanced.get_depth_table()
        table.depthUnits = units
        advanced.set_depth_table(table)
        pipeline.start(config)
        try:
            depth = pipeline.wait_for_frames().get_depth_frame()
            assert depth.get_units() == pytest.approx(units * 1e-6)
        finally:
            pipeline.stop()


def test_depth_units_from_advanced_mode(test_device_wrapped, restore_depth_table):
    """Depth units changed through the advanced depth table while streaming must reach the frames and the depth sensor"""
    dev, ctx = test_device_wrapped
    require_dds_depth_units(dev)

    def depth_meters():
        # Let the FW apply the change and older frames drain; the stream restarts with a few empty frames.
        # Saturated pixels follow the units, so they are not distances: NaN, like holes.
        for i in range(90):
            frame = pipeline.wait_for_frames().get_depth_frame()
            raw = np.asanyarray(frame.get_data())
            valid = (raw > 0) & (raw < 0xFFFF)
            if i >= 30 and valid.sum() >= raw.size // 20:
                break
        if valid.sum() < raw.size // 20:
            log.warning(f"only {valid.sum()} of {raw.size} depth pixels are valid")
        return frame.get_units(), np.where(valid, raw * frame.get_units(), np.nan)

    pipeline = start_depth(dev, ctx)
    try:
        # Write through the streaming device: each device handle keeps its own cached depth scale
        streaming_dev = pipeline.get_active_profile().get_device()
        am = rs.rs400_advanced_mode(streaming_dev)
        ds = streaming_dev.first_depth_sensor()
        _, baseline = depth_meters()
        for units in (2000, 500):  # micrometers; 500 still covers 32m, so no far pixel saturates
            dt = am.get_depth_table()
            dt.depthUnits = units
            am.set_depth_table(dt)
            expected = units * 1e-6
            frame_units, distance = depth_meters()
            # Over DDS the option value follows the frames by about a second
            deadline = time.time() + 3
            while ds.get_depth_scale() != pytest.approx(expected, rel=1e-3) and time.time() < deadline:
                time.sleep(0.1)
            check.almost_equal(frame_units, expected, rel=1e-3, msg=f"frame units after setting {units}um")
            check.almost_equal(ds.get_depth_scale(), expected, rel=1e-3, msg=f"depth scale after setting {units}um")
            if ds.supports(rs.option.depth_units):
                check.almost_equal(ds.get_option(rs.option.depth_units), expected, rel=1e-3)
            # The scene did not move, so each pixel's distance must not follow the units. Only pixels valid
            # in both frames count (NaN otherwise), so a change in fill or clamping cannot move the result.
            ratio = distance / baseline
            usable = np.isfinite(ratio)  # pixels valid in both frames
            if np.count_nonzero(usable) >= 0.05 * usable.size:  # at least 5% of the image
                check.almost_equal(float(np.nanmedian(ratio)), 1.0, rel=0.10, msg=f"distance ratio after setting {units}um")
            else:
                log.warning(f"too few depth pixels valid in both frames after setting {units}um, not checking distance")
    finally:
        pipeline.stop()
