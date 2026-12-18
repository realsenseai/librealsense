# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

import pytest
import json
import pyrsutils as rsutils
from rspy.json_compare import check_equal_jsons
from rspy.pytest.device_helpers import require_min_fw_version, require_min_driver_version, is_d585_on_gmsl
import logging
log = logging.getLogger(__name__)

pytestmark = [
    pytest.mark.device_each("D585"),
    pytest.mark.device_exclude("D585S"),  # D585S does not serve the depth mapping params
    pytest.mark.requires(fw="7.59.46744"),  # first FW that serves the params (with a synchronous set); older FW rejects the control
]


# First FW that publishes the params as a V4L2 control over GMSL (CID base + 79)
GMSL_MIN_FW = rsutils.version( "7.62.47850.19439" )
# First d4xx driver whose control window holds the 1024-byte params (1.0.8.18 was released both before and after the change)
GMSL_MIN_DRIVER = rsutils.version( "1.0.8.19" )


depth_mapping_params = {
    "camera_position": {
        "rotation": [[0.0, 0.0, 1.0],
                     [-1.0, 0.0, 0.0],
                     [0.0, -1.0, 0.0]],
        "translation": [0.0, 0.0, 0.3]
    },
    "occupancy_grid_params": {
        "grid_cell_size": 60,
        "cell_threshold_factor": 0.03,
        "polynomial_bias": 3.0,
        "surface_height": 0.12
    }
}


def as_str(params):
    # Compact: the whole JSON document has to fit in 1016 bytes
    return json.dumps(params, separators=(",", ":"))


def sent_subset(params, sent):
    # Set is a partial update, so compare only the keys that were sent
    return {section: {key: params[section][key] for key in sent[section]} for section in sent}


@pytest.fixture(scope="module", autouse=True)
def require_gmsl_params_support(test_device):
    """Over GMSL the params need a FW and a d4xx driver that publish the control; skip the module otherwise."""
    dev, _ = test_device
    if is_d585_on_gmsl( dev ):
        require_min_fw_version( dev, GMSL_MIN_FW, "depth mapping params over GMSL" )
        require_min_driver_version( dev, GMSL_MIN_DRIVER, "depth mapping params over GMSL" )


def params_sensor(dev):
    # D585 legacy keeps its Depth Mapping Camera; the other D585s serve the params on the Perception sensor
    cameras = [s for s in dev.query_sensors() if s.is_depth_mapping_sensor()]
    return cameras[0].as_depth_mapping_sensor() if cameras else dev.first_perception_sensor()


@pytest.fixture
def depth_mapping_sensor(test_device):
    """Yield depth_mapping_sensor with the original params saved/restored around the test."""
    dev, _ = test_device
    depth_mapping_sensor = params_sensor(dev)
    original_params = json.loads(depth_mapping_sensor.get_depth_mapping_params())
    # FW omits camera_position until the first write, and a camera can't be made unconfigured again
    if "camera_position" not in original_params:
        pytest.skip("camera never configured; a set could not be undone")
    yield depth_mapping_sensor
    depth_mapping_sensor.set_depth_mapping_params(as_str(original_params))
    log.debug("depth mapping params successfully restored")
    assert check_equal_jsons(json.loads(depth_mapping_sensor.get_depth_mapping_params()), original_params)


def test_get_depth_mapping_params(test_device):
    dev, _ = test_device
    params = json.loads(params_sensor(dev).get_depth_mapping_params())
    log.debug("depth mapping params successfully downloaded")
    assert isinstance(params, dict)


def test_set_depth_mapping_params(depth_mapping_sensor):
    depth_mapping_sensor.set_depth_mapping_params(as_str(depth_mapping_params))
    log.debug("depth mapping params successfully uploaded")
    params = json.loads(depth_mapping_sensor.get_depth_mapping_params())
    assert check_equal_jsons(sent_subset(params, depth_mapping_params), depth_mapping_params)


def assert_rejected(sensor, params, code):
    before = json.loads(sensor.get_depth_mapping_params())
    with pytest.raises(RuntimeError, match=code):
        sensor.set_depth_mapping_params(as_str(params))
    # A rejected set leaves the params as they were
    assert check_equal_jsons(json.loads(sensor.get_depth_mapping_params()), before)


def test_set_unknown_key_is_rejected(depth_mapping_sensor):
    assert_rejected(depth_mapping_sensor, {"occupancy_grid_params": {"no_such_key": 1}}, "UNKNOWN_KEY")


def test_set_out_of_range_is_rejected(depth_mapping_sensor):
    assert_rejected(depth_mapping_sensor, {"occupancy_grid_params": {"grid_cell_size": -1}}, "OUT_OF_RANGE")


planefit_fw = rsutils.version("7.62.47636.19103")


@pytest.fixture
def depth_mapping_group_sensor(test_device, depth_mapping_sensor):
    # FW 7.59.46979 rejects the depth_mapping_params group with UNKNOWN_KEY; the plane-fit FW serves it
    require_min_fw_version(test_device[0], planefit_fw, "depth_mapping_params group")
    return depth_mapping_sensor


def test_set_depth_mapping_group(depth_mapping_group_sensor):
    sent = {"enable_ray_casting": False, "ray_casting_threshold": 60, "enable_cliffs": True, "cliffs_threshold": 5,
            "cliffs_max_range": 3.0, "cliffs_min_drop": 0.1, "segmentation_merge_height": 0.2,
            "surface_height_slope": 0.05, "surface_height_slope_start": 2.0, "surface_height_max": 0.2}
    depth_mapping_group_sensor.set_depth_mapping_params(as_str({"depth_mapping_params": sent}))
    # The whole group is compared, so a key FW leaves out fails too
    assert check_equal_jsons(json.loads(depth_mapping_group_sensor.get_depth_mapping_params())["depth_mapping_params"], sent)


@pytest.mark.parametrize("params, code", [
    ({"ray_casting_threshold": 101}, "OUT_OF_RANGE"),
    ({"cliffs_threshold": 21}, "OUT_OF_RANGE"),
    ({"cliffs_max_range": 10.5}, "OUT_OF_RANGE"),
    ({"cliffs_min_drop": 0.6}, "OUT_OF_RANGE"),
    ({"segmentation_merge_height": 0.04}, "OUT_OF_RANGE"),
    ({"surface_height_slope": 0.2}, "OUT_OF_RANGE"),
    ({"surface_height_slope_start": 10.5}, "OUT_OF_RANGE"),
    ({"surface_height_max": 1.1}, "OUT_OF_RANGE"),
    ({"enable_cliffs": "yes"}, "WRONG_TYPE"),
    ({"cliffs_threshold": 2.5}, "WRONG_TYPE"),
    ({"no_such_key": 1}, "UNKNOWN_KEY"),
])
def test_set_depth_mapping_group_is_rejected(depth_mapping_group_sensor, params, code):
    assert_rejected(depth_mapping_group_sensor, {"depth_mapping_params": params}, code)


planefit_defaults = {"enable": False, "hold_frames": 15, "fit_interval": 1, "search_angle": 60.0, "search_below": 0.4,
                     "search_above": 0.4, "guard_height": 0.1, "guard_angle": 10.0, "fallback_widen": 0.5}


def get_planefit(sensor):
    return json.loads(sensor.get_depth_mapping_params())["planefit_params"]


def set_planefit(sensor, planefit):
    sensor.set_depth_mapping_params(as_str({"planefit_params": planefit}))


@pytest.fixture
def planefit_sensor(test_device, depth_mapping_sensor):
    """depth_mapping_sensor mounted at 0.3 m, with the plane-fit params at their defaults (every guard within its search)."""
    require_min_fw_version(test_device[0], planefit_fw, "plane-fit params")
    depth_mapping_sensor.set_depth_mapping_params(as_str({"camera_position": depth_mapping_params["camera_position"],
                                                          "planefit_params": planefit_defaults}))
    return depth_mapping_sensor


def test_get_planefit_params(planefit_sensor):
    assert set(get_planefit(planefit_sensor)) == set(planefit_defaults)


@pytest.mark.parametrize("sent", [
    {"enable": True, "hold_frames": 30, "fit_interval": 2, "search_angle": 15.0, "search_below": 0.3,
     "search_above": 0.5, "guard_height": 0.1, "guard_angle": 5.0, "fallback_widen": 1.0},
    # Lower bounds
    {"enable": True, "hold_frames": 0, "fit_interval": 1, "search_angle": 1.0, "search_below": 0.05,
     "search_above": 0.05, "guard_height": 0.0, "guard_angle": 0.0, "fallback_widen": 0.0},
])
def test_set_planefit_params(planefit_sensor, sent):
    set_planefit(planefit_sensor, sent)
    assert check_equal_jsons(get_planefit(planefit_sensor), sent)


@pytest.mark.parametrize("planefit, code", [
    ({"hold_frames": 256}, "OUT_OF_RANGE"),
    ({"fit_interval": 0}, "OUT_OF_RANGE"),
    ({"search_angle": 90.0}, "OUT_OF_RANGE"),
    ({"search_below": 0.04}, "OUT_OF_RANGE"),
    ({"search_above": 2.1}, "OUT_OF_RANGE"),
    ({"guard_height": 1.1}, "OUT_OF_RANGE"),
    ({"guard_angle": 46.0}, "OUT_OF_RANGE"),
    ({"fallback_widen": 5.5}, "OUT_OF_RANGE"),
    ({"enable": "yes"}, "WRONG_TYPE"),
    ({"hold_frames": 1.5}, "WRONG_TYPE"),
    ({"max_angle": 30.0}, "UNKNOWN_KEY"),
    # A guard wider than its search, while plane fit is on; the fixture mounts the camera at 0.3 m
    ({"enable": True, "search_below": 0.2, "search_above": 0.2, "guard_height": 0.5}, "OUT_OF_RANGE"),
    ({"enable": True, "search_below": 2.0, "search_above": 2.0, "guard_height": 0.3}, "OUT_OF_RANGE"),  # above Z - 0.05
    ({"enable": True, "search_below": 0.4, "search_above": 0.1, "guard_height": 0.2}, "OUT_OF_RANGE"),  # above search_above
    ({"enable": True, "search_angle": 15.0, "guard_angle": 30.0}, "OUT_OF_RANGE"),
    ({"enable": True, "search_angle": 60.0, "guard_angle": 25.0}, "OUT_OF_RANGE"),  # above the fixed 20 deg cone
])
def test_set_planefit_is_rejected(planefit_sensor, planefit, code):
    assert_rejected(planefit_sensor, {"planefit_params": planefit}, code)


def test_planefit_guards_are_checked_when_enabled(planefit_sensor):
    wide_guard = {"search_below": 0.2, "search_above": 0.2, "guard_height": 0.5}
    set_planefit(planefit_sensor, {"enable": False, **wide_guard})  # not checked while plane fit is off
    assert_rejected(planefit_sensor, {"planefit_params": {"enable": True}}, "OUT_OF_RANGE")  # turning it on checks the stored guard
    set_planefit(planefit_sensor, {"enable": True, "guard_height": 0.1})
    assert get_planefit(planefit_sensor)["enable"]
