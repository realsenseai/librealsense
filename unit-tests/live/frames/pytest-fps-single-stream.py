# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
Test FPS accuracy for single depth and color streams at various frame rates.
Verify that actual fps is within 10% of requested, with manual exposure (half the frame time)
on every build and auto exposure added on nightly. Nightly also checks color fps with AE priority on in a
bright scene on RealTek-ISP SKUs; brightness comes from pixels, since actual_exposure metadata may echo the
host-set exposure rather than AE's choice.
"""

import pytest
import pyrealsense2 as rs
import pyrsutils as rsutils
import fps_helper
import platform
import logging
import statistics
import time
import numpy as np
from rspy.pytest.device_helpers import require_min_fw_version
from rspy.snippets import is_d585_dual_rgb
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D500*"),
    pytest.mark.device_exclude("D555"),
]

TESTED_FPS =          [5,  6,  15, 30, 60, 90]
TIME_TO_TEST_FPS =    [8,  8,  5,  4,  3,  2]
FPS_TOLERANCE = 0.10

AE_PRIORITY_SKUS = ("D436", "D455", "D457")   # RealTek ISP color
AE_PROBE_STEADY, MANUAL_PROBE_STEADY, PROBE_COUNT = 3.0, 1.5, 2.0
AE_PRIORITY_STEADY, AE_PRIORITY_COUNT = 3.0, 6.0   # AE converges after start; then count fps
LUMA_SAMPLE_STRIDE = 97       # sample every Nth byte, keeps the frame callback cheap

fps_helper.TIME_FOR_STEADY_STATE = 1.2  # counted from the first frame (fps_helper); time to first frame is the t2ff tests' job

auto_nightly = pytest.param("auto", marks=pytest.mark.context("nightly"))
exposure_modes = pytest.mark.parametrize("exposure", ["manual", auto_nightly])


def set_exposure_half_frame_time(sensor, requested_fps):
    """Set sensor exposure to half the frame time for the given requested_fps.
    Returns the exposure in microseconds, or None if the sensor has no exposure option.
    """
    if not sensor.supports(rs.option.exposure):
        return None
    r = sensor.get_option_range(rs.option.exposure)
    desired_us = 1e6 / requested_fps / 2
    # RGB sensors take 100 microsecond units; depth sensors (also D405/D401 color) take microseconds
    desired_units = round(desired_us / (100.0 if sensor.is_color_sensor() else 1.0))
    sensor.set_option(rs.option.exposure, min(max(desired_units, r.min), r.max))
    return desired_us


def check_fps_ladder(sensor, exposure, label, matches):
    """Stream each TESTED_FPS rate the sensor offers; return (rates tested, failures)."""
    # A manual run before this one leaves auto exposure off; write only on change, D585S rejects any write in run mode
    auto = int(exposure == "auto")
    if sensor.supports(rs.option.enable_auto_exposure) and sensor.get_option(rs.option.enable_auto_exposure) != auto:
        sensor.set_option(rs.option.enable_auto_exposure, auto)
    if sensor.supports(rs.option.auto_exposure_priority):
        sensor.set_option(rs.option.auto_exposure_priority, 0)

    tested, failures = 0, []
    for requested_fps, count_time in zip(TESTED_FPS, TIME_TO_TEST_FPS):
        profile = next((p for p in sensor.profiles if p.fps() == requested_fps and matches(p)), None)
        if profile is None:
            log.info(f"Requested fps: {requested_fps:.1f} [Hz], not supported")
            continue

        tested += 1
        exposure_us = set_exposure_half_frame_time(sensor, requested_fps) if exposure == "manual" else None
        fps_helper.TIME_TO_COUNT_FRAMES = count_time
        fps = fps_helper.measure_fps({sensor: [profile]}).get(profile.stream_name(), 0)
        # FW: the HW monitor stays 'not ready' for over 1 s after a slow stream stops, and on Windows a D405
        # stream opened under 2 s after a high fps stream stops can get no frames
        time.sleep(2)
        log.info(f"Exposure: {f'{exposure_us / 1000:.1f} [msec]' if exposure_us else exposure}, "
                 f"requested fps: {requested_fps:.1f} [Hz], actual fps: {fps:.1f} [Hz]")
        delta_Hz = requested_fps * FPS_TOLERANCE
        if not (requested_fps - delta_Hz <= fps <= requested_fps + delta_Hz):
            failures.append(f"{label} {requested_fps}Hz: got {fps:.1f}Hz")
    return tested, failures


@exposure_modes
def test_depth_fps(test_device, exposure):
    dev, ctx = test_device
    product_line = dev.get_info(rs.camera_info.product_line)
    camera_name = dev.get_info(rs.camera_info.name)
    if exposure == "manual" and "D585S" in camera_name:
        pytest.skip("D585S rejects manual depth exposure in run mode and throttles the frame rate in service mode")
    if exposure == "manual" and "D585" in camera_name and dev.get_info(rs.camera_info.connection_type) == "GMSL":
        require_min_fw_version(dev, rsutils.version("7.62.0.0"), "depth fps with manual exposure")

    log.info(f"Testing depth fps ({exposure} exposure) {product_line} device - {platform.system()} OS")
    log.info(f"Device: {camera_name}, firmware: {dev.get_info(rs.camera_info.firmware_version)}")

    # On D585S the operational depth resolution is 1280x720; 1280x960 is service mode only
    # and 60 fps is only available in bypass mode
    _, failures = check_fps_ladder(dev.first_depth_sensor(), exposure, "Depth",
                                   lambda p: p.stream_type() == rs.stream.depth
                                   and p.format() == rs.format.z16
                                   and ((p.as_video_stream_profile().height() == 720 and p.fps() != 60) if "D585S" in camera_name else True))

    assert not failures, "Depth FPS out of tolerance:\n" + "\n".join(failures)


color_manual_fails = pytest.mark.known_issue("RSDEV-17160", device="D585S", fw="8.62.47636",
                                             reason="Color 5 fps with manual exposure streams at 4 Hz")


@pytest.mark.parametrize("exposure", [pytest.param("manual", marks=color_manual_fails), auto_nightly])
def test_color_fps(test_device, exposure):
    dev, ctx = test_device
    product_line = dev.get_info(rs.camera_info.product_line)
    product_name = dev.get_info(rs.camera_info.name)

    if product_line == "D400" and exposure == "manual":
        require_min_fw_version(dev, rsutils.version(5, 17, 4, 6), "color manual exposure FPS")

    if is_d585_dual_rgb(product_name):
        require_min_fw_version(dev, rsutils.version(7, 62, 0, 0), "D585 dual RGB color fps")

    log.info(f"Testing color fps ({exposure} exposure) {product_line} device - {platform.system()} OS")

    # D405 and D401 expose color through the depth sensor (no separate color sensor)
    try:
        cs = dev.first_color_sensor()
    except RuntimeError:
        if 'D405' in product_name or 'D401' in product_name or is_d585_dual_rgb(product_name):
            cs = dev.first_depth_sensor()
        elif 'D421' in product_name:
            pytest.skip(f"Device {product_name} has no color sensor")
        else:
            raise

    # D405/D401 FW gets no frames on an auto exposure 90 fps start right after the RAW 60 fps profile
    skip_90 = exposure == "auto" and ('D405' in product_name or 'D401' in product_name)
    if skip_90:
        log.info("Skipping color 90 fps with auto exposure: FW gets no frames after the RAW 60 fps profile")

    # Resolution does not affect FPS accuracy
    tested, failures = check_fps_ladder(cs, exposure, "Color",
                                        lambda p: p.stream_type() == rs.stream.color and p.format() == rs.format.rgb8
                                        and not (skip_90 and p.fps() == 90))

    assert tested > 0, f"No color profiles found on {product_name} — test ran no FPS checks"
    assert not failures, "Color FPS out of tolerance:\n" + "\n".join(failures)


@pytest.mark.context("nightly")
def test_object_detection_fps(test_device):
    dev, ctx = test_device
    camera_name = dev.get_info(rs.camera_info.name)

    if "D585S" in camera_name or not any(model in camera_name for model in ["D555", "D585"]):
        pytest.skip(f"Object detection is not expected on {camera_name}")

    ps = dev.first_perception_sensor()

    op = next((p for p in ps.profiles if p.stream_type() == rs.stream.object_detection), None)
    assert op is not None, "Perception sensor has no object-detection profile"

    requested_fps = op.fps()
    fps_helper.TIME_TO_COUNT_FRAMES = 5
    fps_dict = fps_helper.measure_fps({ps: [op]})
    fps = fps_dict.get(op.stream_name(), 0)
    log.info(f"Requested fps: {requested_fps:.1f} [Hz], actual fps: {fps:.1f} [Hz]")

    delta_Hz = requested_fps * FPS_TOLERANCE
    assert fps >= requested_fps - delta_Hz and fps <= requested_fps + delta_Hz, \
        f"Object Detection {requested_fps}Hz: got {fps:.1f}Hz"


def stream_luma(sensor, profile, steady_time, count_time):
    """Stream the profile and return the median mean-pixel value (0-255) of the frames after steady_time."""
    state = {'counting': False, 'lumas': []}

    def on_frame(frame):
        if state['counting']:
            data = np.asanyarray(frame.get_data()).reshape(-1)
            state['lumas'].append(float(data[::LUMA_SAMPLE_STRIDE].mean()))

    sensor.open(profile)
    try:
        sensor.start(on_frame)
        try:
            time.sleep(steady_time)
            state['counting'] = True
            time.sleep(count_time)
            state['counting'] = False
        finally:
            sensor.stop()
    finally:
        sensor.close()
    lumas = state['lumas']
    assert lumas, "Brightness probe received no color frames: the color stream is not delivering"
    return statistics.median(lumas)


def calibrate_scene(sensor, profile, fps):
    """Return (AE-converged luma with fixed fps, luma at half-period manual exposure and minimum gain)."""
    sensor.set_option(rs.option.enable_auto_exposure, 1)
    sensor.set_option(rs.option.auto_exposure_priority, 0)   # fps stays fixed, AE may use up to a full period
    ae_luma = stream_luma(sensor, profile, AE_PROBE_STEADY, PROBE_COUNT)

    sensor.set_option(rs.option.enable_auto_exposure, 0)
    exposure_us = set_exposure_half_frame_time(sensor, fps)
    if sensor.supports(rs.option.gain):
        sensor.set_option(rs.option.gain, sensor.get_option_range(rs.option.gain).min)
    half_luma = stream_luma(sensor, profile, MANUAL_PROBE_STEADY, PROBE_COUNT)
    log.info(f"Brightness calibration: AE mean pixel {ae_luma:.1f}, "
             f"manual {exposure_us / 1000:.2f} msec mean pixel {half_luma:.1f}")
    return ae_luma, half_luma


@pytest.fixture
def ae_priority_color_sensor(test_device):
    """The color sensor of a RealTek-ISP SKU, with AE/exposure/gain restored to their pre-test values on teardown."""
    dev, _ = test_device
    product_name = dev.get_info(rs.camera_info.name)
    if not any(sku in product_name for sku in AE_PRIORITY_SKUS):
        pytest.skip(f"{product_name} has no RealTek ISP color")
    cs = dev.first_color_sensor()
    if not cs.supports(rs.option.auto_exposure_priority):
        pytest.skip(f"{product_name} color has no AE priority on this FW")
    orig_ae = cs.get_option(rs.option.enable_auto_exposure)
    orig_priority = cs.get_option(rs.option.auto_exposure_priority)
    orig_exposure = cs.get_option(rs.option.exposure)
    orig_gain = cs.get_option(rs.option.gain) if cs.supports(rs.option.gain) else None
    try:
        yield cs
    finally:
        cs.set_option(rs.option.enable_auto_exposure, 0)
        cs.set_option(rs.option.exposure, orig_exposure)
        if orig_gain is not None:
            cs.set_option(rs.option.gain, orig_gain)
        cs.set_option(rs.option.auto_exposure_priority, orig_priority)
        cs.set_option(rs.option.enable_auto_exposure, orig_ae)


@pytest.mark.context("nightly")
@pytest.mark.parametrize("fps", [30, 60])
def test_color_fps_ae_priority(test_device, ae_priority_color_sensor, fps, monkeypatch):
    dev, _ = test_device
    cs = ae_priority_color_sensor
    product_name = dev.get_info(rs.camera_info.name)
    log.info(f"Testing color fps {fps} with AE priority on, {product_name}, "
             f"firmware: {dev.get_info(rs.camera_info.firmware_version)}")

    profile = next((p for p in cs.profiles if p.stream_type() == rs.stream.color and p.fps() == fps
                    and p.format() == rs.format.rgb8), None)
    assert profile is not None, f"{product_name} has no rgb8 color profile at {fps} fps"

    ae_luma, half_luma = calibrate_scene(cs, profile, fps)
    if half_luma < ae_luma:
        pytest.skip(f"Scene too dark: half-frame-period exposure gives mean pixel {half_luma:.1f}, below the "
                    f"AE result {ae_luma:.1f}; an AE-priority fps drop at {fps} fps would be legitimate")

    cs.set_option(rs.option.enable_auto_exposure, 1)
    cs.set_option(rs.option.auto_exposure_priority, 1)
    monkeypatch.setattr(fps_helper, "TIME_FOR_STEADY_STATE", AE_PRIORITY_STEADY)
    monkeypatch.setattr(fps_helper, "TIME_TO_COUNT_FRAMES", AE_PRIORITY_COUNT)
    measured_fps = fps_helper.measure_fps({cs: [profile]}).get(profile.stream_name(), 0)

    log.info(f"Requested {fps} fps, measured {measured_fps:.1f} fps, scene mean pixel {ae_luma:.1f}")
    delta_Hz = fps * FPS_TOLERANCE
    assert fps - delta_Hz <= measured_fps <= fps + delta_Hz, (
        f"Color {fps} fps with AE priority on in a bright scene (mean pixel {ae_luma:.1f}): got {measured_fps:.1f} fps")
