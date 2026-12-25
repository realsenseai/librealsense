# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# D401 raw dual-RGB (GMSL or USB) across every output resolution. Each one is a different demosaic crop/scale of
# the native 1288x808 image, so each gets its own Color 1 + Color 2 run. Nightly: too slow to gate PRs.

import pytest
import pyrealsense2 as rs
import d401_helper as helper
from d401_helper import COLOR1, COLOR2

pytestmark = [
    pytest.mark.device_each( "D401", "D405" ),
    pytest.mark.context( "nightly" ),
]

RESOLUTIONS = [(1280, 720), (848, 480), (640, 480), (640, 360), (480, 270), (424, 240)]


@pytest.fixture( scope="module", autouse=True )
def require_dual_rgb( test_device ):
    dev, _ = test_device
    helper.skip_without_color2( dev )


@pytest.fixture( scope="module", autouse=True )
def drain_fw_log( test_device ):
    dev, _ = test_device
    helper.read_fw_log( dev )   # drop the boot records: a full log drops new ones


@pytest.fixture
def depth_sensor( test_device ):
    dev, _ = test_device
    yield dev.first_depth_sensor()


@pytest.mark.parametrize( "w,h", RESOLUTIONS )
def test_both_colors_stream_at( test_device, depth_sensor, w, h ):
    dev, _ = test_device
    profiles = [helper.require_profile( depth_sensor, COLOR1, rs.format.rgb8, w, h ),
                helper.require_profile( depth_sensor, COLOR2, rs.format.rgb8, w, h )]
    numbers, sizes = helper.stream( dev, depth_sensor, profiles )
    for key in (COLOR1, COLOR2):
        helper.check_rate( numbers, key )
        assert sizes[key] == w * h * 3, f"Color {key[1]} frame is {sizes[key]} bytes, expected {w * h * 3}"
