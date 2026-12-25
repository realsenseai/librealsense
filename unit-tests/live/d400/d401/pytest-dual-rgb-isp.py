# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D401 (GMSL or USB) ISP color next to the raw dual-RGB feature: Color 0 RGB8 must stay on the ISP path, and
# the default configuration must not pull in the raw Color 1 / Color 2. Kept apart from the raw-mode tests: switching
# raw <-> ISP needs a hardware reset, which the test infra does only between files. Nightly, like the raw
# tests: the regressions these guard need the raw path, which only the nightly FW/driver has.

import pytest
import pyrealsense2 as rs
import d401_helper as helper
from d401_helper import COLOR0, COLOR1, COLOR2, DEPTH, IR1, IR2

pytestmark = [
    pytest.mark.device_each( "D401", "D405" ),
    pytest.mark.context( "nightly" ),
]

W, H = 848, 480


@pytest.fixture( scope="module", autouse=True )
def drain_fw_log( test_device ):
    dev, _ = test_device
    helper.read_fw_log( dev )   # drop the boot records: a full log drops new ones


@pytest.fixture
def depth_sensor( test_device ):
    dev, _ = test_device
    yield dev.first_depth_sensor()


def test_default_config_resolves( test_device ):
    """enable_all_streams() (what rs-capture uses) resolves and streams ISP Color 0 without the raw colors.
    This used to fail: the raw color was default-tagged, and it cannot stream together with IR."""
    dev, ctx = test_device
    helper.skip_without_color2( dev )   # without the raw colors the assertions below would pass trivially
    pipe = rs.pipeline( ctx )
    cfg = rs.config()
    cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
    cfg.enable_all_streams()
    streams = { (s.stream_type(), s.stream_index()) for s in cfg.resolve( rs.pipeline_wrapper( pipe ) ).get_streams() }
    assert COLOR0 in streams, f"default configuration has no ISP color: {sorted( streams )}"
    assert not { COLOR1, COLOR2 } & streams, f"default configuration includes a raw color: {sorted( streams )}"
    assert DEPTH in streams, f"default configuration has no depth: {sorted( streams )}"
    pipe.start( cfg )
    try:
        for _ in range( 30 ):
            pipe.wait_for_frames()
    finally:
        pipe.stop()


def test_isp_color_with_depth_and_infrared( test_device, depth_sensor ):
    """Color 0 RGB8 stays on the ISP path, so it streams alongside depth and both IRs. Checked
    indirectly: on the raw path the open is refused or IR delivers no frames, so full-rate IR next to
    Color 0 means the ISP path was used."""
    # Only meaningful with the raw path; older FW/driver (e.g. 5.17.3.10 + 1.0.4.9) also can't stream
    # all four of these streams at once on GMSL
    dev, _ = test_device
    helper.skip_without_color2( dev )
    profiles = [helper.need_profile( depth_sensor, DEPTH, rs.format.z16, W, H ),
                helper.need_profile( depth_sensor, IR1, rs.format.y8, W, H ),
                helper.need_profile( depth_sensor, IR2, rs.format.y8, W, H ),
                helper.need_profile( depth_sensor, COLOR0, rs.format.rgb8, W, H )]
    numbers, sizes = helper.stream( dev, depth_sensor, profiles )
    for key in (DEPTH, IR1, IR2, COLOR0):
        helper.check_rate( numbers, key )
    assert sizes[COLOR0] == W * H * 3, f"Color 0 frame is {sizes[COLOR0]} bytes, expected {W * H * 3}"
