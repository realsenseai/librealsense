# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2025 RealSense, Inc. All Rights Reserved.

import pytest
import pyrealsense2 as rs
import json
import locale
import time
import threading
import logging
from rspy.snippets import is_dds_dev, is_d585_dual_rgb
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.extras_type_exclude("GMSL"),   # the USB dual RGB and GMSL dedicated sensor runs cover it
    pytest.mark.device_each("D400*"),
    pytest.mark.device_each("D500*"),
]


def get_am_dev(dev):
    return rs.rs400_advanced_mode(dev)


_module_state = {}

# D535 / D585 2C, 3C, F and prototypes (d5x5_family_pids in d500-private.h)
D5X5_PIDS = {'0C01', '0C02', '0C03', '0C04', '0C05', '0C06', '0C07', '0C08'}


def set_preset(dev, preset):
    dev.first_depth_sensor().set_option(rs.option.visual_preset, int(preset))
    if is_dds_dev(dev):
        time.sleep(1)  # Command is handled in the DDS device, not host. It may take some time to be fully handled.


def test_advanced_mode_support(test_device_wrapped):
    """Prerequisite: camera must be in advanced mode. All CI cameras should already be enabled."""
    _module_state.clear()  # flags are per camera - this is the first test on each
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    assert am_dev is not None
    assert am_dev.is_enabled()
    _module_state['am_ok'] = True


def test_visual_preset_support(test_device_wrapped):
    """Cameras with advanced mode enabled should support visual preset."""
    if not _module_state.get('am_ok'):
        pytest.skip("prerequisite test_advanced_mode_support failed")
    dev, ctx = test_device_wrapped
    depth_sensor = dev.first_depth_sensor()
    assert depth_sensor.supports(rs.option.visual_preset)
    _module_state['preset_ok'] = True


@pytest.mark.known_issue("RSDEV-17283", device="D585 Prototype", reason="preset sometimes not loaded on the first stream")
def test_default_preset_matches_fw_defaults(test_device_wrapped):
    """The SDK Default preset must hold the FW default values. Runs before any test changes a control."""
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    # Skipped at runtime: a per-test device marker lets pytest run this test after controls were changed
    name = dev.get_info(rs.camera_info.name)
    if dev.get_info(rs.camera_info.product_line) != "D500" or 'D555' in name or 'D585S' in name:
        pytest.skip("checked on D5x5 except D555 and D585S (default_585 in presets.cpp)")
    am_dev = get_am_dev(dev)
    # FW loads its default preset on the first stream start, not at boot
    depth_sensor = dev.first_depth_sensor()
    depth_sensor.open(next(p for p in depth_sensor.get_stream_profiles() if p.stream_type() == rs.stream.depth))
    first_frame = threading.Event()
    depth_sensor.start(lambda f: first_frame.set())
    got_frame = first_frame.wait(5)
    depth_sensor.stop()
    depth_sensor.close()
    assert got_frame, "no depth frame within 5s"
    fw_values = json.loads(am_dev.serialize_json())['parameters']
    set_preset(dev, rs.rs400_visual_preset.default)
    sdk_values = json.loads(am_dev.serialize_json())['parameters']
    mismatches = {k: (fw_values.get(k), sdk_values.get(k)) for k in fw_values.keys() | sdk_values.keys()
                  if fw_values.get(k) != sdk_values.get(k)}
    assert not mismatches, f"(FW default, SDK Default preset) mismatches: {mismatches}"


@pytest.mark.context("nightly")
@pytest.mark.flaky(reruns=2)  # See FW stability issue RSDSO-18908
def test_set_presets(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    depth_sensor = dev.first_depth_sensor()
    if dev.get_info(rs.camera_info.product_id).upper() in D5X5_PIDS:
        # Default is the only preset offered on D585 / D535
        assert depth_sensor.get_option_range(rs.option.visual_preset).max == rs.rs400_visual_preset.default
        with pytest.raises(RuntimeError):
            set_preset(dev, rs.rs400_visual_preset.high_accuracy)
        presets = (rs.rs400_visual_preset.default,)
    else:
        presets = (rs.rs400_visual_preset.high_accuracy, rs.rs400_visual_preset.default)
    for preset in presets:
        set_preset(dev, preset)
        assert depth_sensor.get_option(rs.option.visual_preset) == preset


@pytest.mark.context("nightly")
@pytest.mark.flaky(reruns=2)
def test_save_load_preset(test_device_wrapped):
    """Editing a control switches the preset to custom; loading the saved JSON restores the control"""
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    depth_sensor = dev.first_depth_sensor()
    am_dev = get_am_dev(dev)
    set_preset(dev, rs.rs400_visual_preset.default)
    saved_values = am_dev.serialize_json()
    depth_control_group = am_dev.get_depth_control()
    saved_threshold = depth_control_group.textureCountThreshold
    depth_control_group.textureCountThreshold = 250
    am_dev.set_depth_control(depth_control_group)
    time.sleep(0.1)  # Give camera time to handle the command
    assert depth_sensor.get_option(rs.option.visual_preset) == rs.rs400_visual_preset.custom

    am_dev.load_json(saved_values)
    assert am_dev.get_depth_control().textureCountThreshold == saved_threshold


@pytest.mark.context("nightly")
@pytest.mark.flaky(reruns=2)
def test_setting_color_options(test_device_wrapped):
    """Setting visual preset should update color sensor options on D400 but not D500.

    Uses Hue (not Gain/Exposure) to avoid auto-exposure interference.
    Skipped on cameras without a color sensor or without Hue support (e.g. D457).
    """
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    product_line = dev.get_info(rs.camera_info.product_line)
    product_name = dev.get_info(rs.camera_info.name)
    if 'D555' in product_name and is_dds_dev(dev):
        pytest.skip("D555 DDS FW resets color options on a preset change")
    depth_sensor = dev.first_depth_sensor()

    # Skipped at runtime: a per-test device_exclude lets pytest run this test before the prerequisite tests
    try:
        color_sensor = dev.first_color_sensor()
    except RuntimeError:
        if 'D401' in product_name or is_d585_dual_rgb(product_name):  # D401 GMSL exposes color through the depth sensor
            color_sensor = depth_sensor
        elif 'D405' in product_name:
            pytest.skip("D405 default preset does not reset hue (see default_405 in presets.cpp)")
        elif any(m in product_name for m in ('D421', 'D430', 'Dual RGB')):
            pytest.skip("No color sensor")
        else:
            raise

    if not color_sensor.supports(rs.option.hue):
        pytest.skip("Color sensor does not support hue option")

    color_sensor.set_option(rs.option.hue, 123)
    assert color_sensor.get_option(rs.option.hue) == 123

    depth_sensor.set_option(rs.option.visual_preset, int(rs.rs400_visual_preset.default))
    if product_line == "D400":
        # D400 devices set color options as part of preset setting
        assert color_sensor.get_option(rs.option.hue) != 123
    elif product_line == "D500":
        # D500 devices do not set color options as part of preset setting
        assert color_sensor.get_option(rs.option.hue) == 123
    else:
        pytest.fail(f"Unsupported product line: {product_line}")


def test_set_depth_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    dc = am_dev.get_depth_control()
    dc.plusIncrement = 11
    dc.minusDecrement = 12
    dc.deepSeaMedianThreshold = 13
    dc.scoreThreshA = 14
    dc.scoreThreshB = 22
    dc.textureDifferenceThreshold = 23
    dc.textureCountThreshold = 24
    dc.deepSeaSecondPeakThreshold = 25
    dc.deepSeaNeighborThreshold = 26
    dc.lrAgreeThreshold = 27
    am_dev.set_depth_control(dc)
    new_dc = am_dev.get_depth_control()
    assert new_dc.plusIncrement == 11
    assert new_dc.minusDecrement == 12
    assert new_dc.deepSeaMedianThreshold == 13
    assert new_dc.scoreThreshA == 14
    assert new_dc.scoreThreshB == 22
    assert new_dc.textureDifferenceThreshold == 23
    assert new_dc.textureCountThreshold == 24
    assert new_dc.deepSeaSecondPeakThreshold == 25
    assert new_dc.deepSeaNeighborThreshold == 26
    assert new_dc.lrAgreeThreshold == 27


def test_set_rsm(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    rsm = am_dev.get_rsm()
    rsm.diffThresh = 3.4
    rsm.sloRauDiffThresh = 1.1875 # 1.2 was out of step
    rsm.rsmBypass = 1
    rsm.removeThresh = 123
    am_dev.set_rsm(rsm)
    new_rsm = am_dev.get_rsm()
    assert new_rsm.diffThresh == pytest.approx(3.4, abs=0.01)
    assert new_rsm.sloRauDiffThresh == pytest.approx(1.1875, abs=0.01)
    assert new_rsm.removeThresh == 123


def test_set_rau(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    rau = am_dev.get_rau_support_vector_control()
    rau.minWest = 1
    rau.minEast = 2
    rau.minWEsum = 3
    rau.minNorth = 0
    rau.minSouth = 1
    rau.minNSsum = 6
    rau.uShrink = 1
    rau.vShrink = 2
    am_dev.set_rau_support_vector_control(rau)
    new_rau = am_dev.get_rau_support_vector_control()
    assert new_rau.minWest == 1
    assert new_rau.minEast == 2
    assert new_rau.minWEsum == 3
    assert new_rau.minNorth == 0
    assert new_rau.minSouth == 1
    assert new_rau.minNSsum == 6
    assert new_rau.uShrink == 1
    assert new_rau.vShrink == 2


def test_set_color_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    color_control = am_dev.get_color_control()
    color_control.disableSADColor = 1
    color_control.disableRAUColor = 0
    color_control.disableSLORightColor = 1
    color_control.disableSLOLeftColor = 0
    color_control.disableSADNormalize = 1
    am_dev.set_color_control(color_control)
    new_cc = am_dev.get_color_control()
    assert new_cc.disableSADColor == 1
    assert new_cc.disableRAUColor == 0
    assert new_cc.disableSLORightColor == 1
    assert new_cc.disableSLOLeftColor == 0
    assert new_cc.disableSADNormalize == 1


def test_set_rau_thresholds_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    rau_tc = am_dev.get_rau_thresholds_control()
    rau_tc.rauDiffThresholdRed = 10
    rau_tc.rauDiffThresholdGreen = 20
    rau_tc.rauDiffThresholdBlue = 30
    am_dev.set_rau_thresholds_control(rau_tc)
    new_rau_tc = am_dev.get_rau_thresholds_control()
    assert new_rau_tc.rauDiffThresholdRed == 10
    assert new_rau_tc.rauDiffThresholdGreen == 20
    assert new_rau_tc.rauDiffThresholdBlue == 30


def test_set_slo_color_thresholds_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    slo_ctc = am_dev.get_slo_color_thresholds_control()
    slo_ctc.diffThresholdRed = 1
    slo_ctc.diffThresholdGreen = 2
    slo_ctc.diffThresholdBlue = 3
    am_dev.set_slo_color_thresholds_control(slo_ctc)
    new_slo_ctc = am_dev.get_slo_color_thresholds_control()
    assert new_slo_ctc.diffThresholdRed == 1
    assert new_slo_ctc.diffThresholdGreen == 2
    assert new_slo_ctc.diffThresholdBlue == 3


def test_set_slo_penalty_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    slo_pc = am_dev.get_slo_penalty_control()
    slo_pc.sloK1Penalty = 1
    slo_pc.sloK2Penalty = 2
    slo_pc.sloK1PenaltyMod1 = 3
    slo_pc.sloK2PenaltyMod1 = 4
    slo_pc.sloK1PenaltyMod2 = 5
    slo_pc.sloK2PenaltyMod2 = 6
    am_dev.set_slo_penalty_control(slo_pc)
    new_slo_pc = am_dev.get_slo_penalty_control()
    assert new_slo_pc.sloK1Penalty == 1
    assert new_slo_pc.sloK2Penalty == 2
    assert new_slo_pc.sloK1PenaltyMod1 == 3
    assert new_slo_pc.sloK2PenaltyMod1 == 4
    assert new_slo_pc.sloK1PenaltyMod2 == 5
    assert new_slo_pc.sloK2PenaltyMod2 == 6


def test_set_hdad(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    hdad = am_dev.get_hdad()
    hdad.lambdaCensus = 1.1
    hdad.lambdaAD = 2.2
    hdad.ignoreSAD = 1
    am_dev.set_hdad(hdad)
    new_hdad = am_dev.get_hdad()
    assert new_hdad.lambdaCensus == pytest.approx(1.1, abs=0.01)
    assert new_hdad.lambdaAD == pytest.approx(2.2, abs=0.01)
    assert new_hdad.ignoreSAD == 1


def test_set_color_correction(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    cc = am_dev.get_color_correction()
    cc.colorCorrection1 = -0.1
    cc.colorCorrection2 = -0.2
    cc.colorCorrection3 = -0.3
    cc.colorCorrection4 = -0.4
    cc.colorCorrection5 = -0.5
    cc.colorCorrection6 = -0.6
    cc.colorCorrection7 = -0.7
    cc.colorCorrection8 = -0.8
    cc.colorCorrection9 = -0.9
    cc.colorCorrection10 = 1.1
    cc.colorCorrection11 = 1.2
    cc.colorCorrection12 = 1.3
    am_dev.set_color_correction(cc)
    new_cc = am_dev.get_color_correction()
    assert new_cc.colorCorrection1 == pytest.approx(-0.1, abs=0.01)
    assert new_cc.colorCorrection2 == pytest.approx(-0.2, abs=0.01)
    assert new_cc.colorCorrection3 == pytest.approx(-0.3, abs=0.01)
    assert new_cc.colorCorrection4 == pytest.approx(-0.4, abs=0.01)
    assert new_cc.colorCorrection5 == pytest.approx(-0.5, abs=0.01)
    assert new_cc.colorCorrection6 == pytest.approx(-0.6, abs=0.01)
    assert new_cc.colorCorrection7 == pytest.approx(-0.7, abs=0.01)
    assert new_cc.colorCorrection8 == pytest.approx(-0.8, abs=0.01)
    assert new_cc.colorCorrection9 == pytest.approx(-0.9, abs=0.01)
    assert new_cc.colorCorrection10 == pytest.approx(1.1, abs=0.01)
    assert new_cc.colorCorrection11 == pytest.approx(1.2, abs=0.01)
    assert new_cc.colorCorrection12 == pytest.approx(1.3, abs=0.01)


@pytest.mark.device_exclude("D500*")  # AE Setpoint is not supported on D500-family devices
def test_set_ae_control(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    aec = am_dev.get_ae_control()
    aec.meanIntensitySetPoint = 1234
    am_dev.set_ae_control(aec)
    new_aec = am_dev.get_ae_control()
    assert new_aec.meanIntensitySetPoint == 1234


def test_set_depth_table(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    dt = am_dev.get_depth_table()
    dt.depthUnits = 100
    dt.depthClampMin = 10
    dt.depthClampMax = 200
    dt.disparityMode = 1
    dt.disparityShift = 2
    am_dev.set_depth_table(dt)
    new_dt = am_dev.get_depth_table()
    assert new_dt.depthUnits == 100
    assert new_dt.depthClampMin == 10
    assert new_dt.depthClampMax == 200
    assert new_dt.disparityMode == 1
    assert new_dt.disparityShift == 2


def test_set_census(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    census = am_dev.get_census()
    census.uDiameter = 5
    census.vDiameter = 6
    am_dev.set_census(census)
    new_census = am_dev.get_census()
    assert new_census.uDiameter == 5
    assert new_census.vDiameter == 6


def test_set_amp_factor(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    af = am_dev.get_amp_factor()
    af.a_factor = 0.12
    am_dev.set_amp_factor(af)
    new_af = am_dev.get_amp_factor()
    assert new_af.a_factor == pytest.approx(0.12, abs=0.005)


def test_get_all_controls_matches_individual_getters(test_device_wrapped):
    """get_all_controls reads every group and mode in one bulk operation - the values must be the ones
    the per-group getters return. A group whose min/max FW does not report gives its value instead."""
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    all_controls = am_dev.get_all_controls()
    # Every group is reported under the name it is read by on its own
    for group in all_controls.keys():
        per_mode = all_controls[group]
        assert len(per_mode) == 3, f"{group}: expected a value, a minimum and a maximum"
        for mode in (0, 1, 2):
            try:
                expected = am_dev[group, mode]
            except RuntimeError:  # FW has no min/max for this group, so the value is expected
                expected = am_dev[group]
            assert repr(per_mode[mode]) == repr(expected), f"{group} mode {mode}"


@pytest.fixture
def comma_decimal_locale():
    # Linux shares the C locale with librealsense; on Windows the library follows the user's region instead
    previous = locale.setlocale(locale.LC_NUMERIC)
    for name in ('de_DE.UTF-8', 'de_DE.utf8', 'da_DK.UTF-8'):
        try:
            log.info(f"LC_NUMERIC set to {locale.setlocale(locale.LC_NUMERIC, name)}")
            break
        except locale.Error:
            continue
    yield
    locale.setlocale(locale.LC_NUMERIC, previous)


def test_json_round_trip_keeps_fractions(test_device_wrapped, comma_decimal_locale):
    """Fractional JSON values must survive load_json() under a comma-decimal locale"""
    if not _module_state.get('am_ok'):
        pytest.skip("prerequisite test_advanced_mode_support failed")
    dev, ctx = test_device_wrapped
    am_dev = get_am_dev(dev)
    rsm = am_dev.get_rsm()
    rsm.diffThresh = 1.8125
    rsm.removeThresh = 81  # saved as 81/168 = 0.482143
    am_dev.set_rsm(rsm)
    params = json.loads(am_dev.serialize_json())['parameters']
    fractions = {k: v for k, v in params.items() if '.' in str(v)}
    assert fractions
    am_dev.load_json(am_dev.serialize_json())
    params = json.loads(am_dev.serialize_json())['parameters']
    assert {k: params[k] for k in fractions} == fractions


def test_return_to_default_visual_preset(test_device_wrapped):
    if not _module_state.get('preset_ok'):
        pytest.skip("prerequisite test_visual_preset_support failed")
    dev, ctx = test_device_wrapped
    depth_sensor = dev.first_depth_sensor()
    depth_sensor.set_option(rs.option.visual_preset, int(rs.rs400_visual_preset.default))
    assert depth_sensor.get_option(rs.option.visual_preset) == rs.rs400_visual_preset.default
