// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#test:donotrun:!linux

#include <unit-tests/catch.h>

#ifdef RS2_USE_V4L2_BACKEND
#include <src/ds/d500/d500-private.h>
#include <src/linux/v4l-mipi-logic.h>
#include <src/linux/v4l-product-ids.h>
#include <linux/videodev2.h>

TEST_CASE( "D535 Passive rectification uses a dedicated Depth register control", "[mipi]" )
{
    using namespace librealsense;
    using namespace librealsense::platform::v4l_mipi_logic;
    auto const selector = ds::d500_xu_id::DUAL_RGB_RECTIFICATION;
    auto const base = V4L2_CTRL_CLASS_CAMERA | 0x4000u;
    REQUIRE( is_d5xx_product_line( ds::D535_2C_PASSIVE_PID ) );
    REQUIRE( selector == 0x0E );
    REQUIRE( xu_to_cid( ds::depth_xu, selector, true ) == base + 81 );
    REQUIRE_FALSE( is_auto_exposure_control( selector ) );
    REQUIRE_THROWS( xu_to_cid( ds::depth_xu, selector, false ) );
    REQUIRE_THROWS( xu_to_cid( ds::mapping_xu, selector, true ) );
    REQUIRE( xu_to_cid( ds::depth_xu, 0x01, true ) == base + 0x20 );  // HWM
}
#endif
