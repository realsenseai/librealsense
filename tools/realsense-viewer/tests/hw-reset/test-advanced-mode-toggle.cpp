// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "viewer-test-helpers.h"

#include <librealsense2/rs_advanced_mode.hpp>

#include <algorithm>
#include <string>


namespace {

rs2::device_model * find_by_serial( viewer_test & test, std::string const & serial )
{
    auto it = std::find_if( test.device_models.begin(), test.device_models.end(),
                            [&]( auto const & m ) { return serial == m->dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ); } );
    return it == test.device_models.end() ? nullptr : it->get();
}

// Toggle from the device menu and wait for the camera to come back from its reset in the new state
bool toggle_advanced_mode( viewer_test & test, std::string const & serial, bool enable )
{
    test.click_device_menu_item( *find_by_serial( test, serial ), "Advanced Mode" );
    test.sleep( 0.5f );
    test.imgui->SetRef( "//$FOCUSED" );
    test.imgui->ItemClick( "Yes" );
    // The state is read once per device object, so only the reconnected camera reports the new one
    return test.wait_until( 120, 0.25f, [&] {
        auto model = find_by_serial( test, serial );
        return model && model->dev.as< rs400::advanced_mode >().is_enabled() == enable;
    } );
}

}  // namespace


// Turning Advanced Mode off removes options from the depth sensor while its panel is open
VIEWER_TEST( "device", "advanced_mode_off" )
{
    auto & first = test.find_first_device_or_exit();
    if( std::string( first.dev.get_info( RS2_CAMERA_INFO_PRODUCT_LINE ) ) != "D400" )
    {
        test.imgui->LogInfo( "Advanced Mode can be toggled on D400 only" );
        return;
    }
    std::string const serial = first.dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER );
    bool const initially_on = first.dev.as< rs400::advanced_mode >().is_enabled();
    if( ! initially_on )
        IM_CHECK( toggle_advanced_mode( test, serial, true ) );

    auto depth_sub = []( rs2::device_model & model ) {
        return *std::find_if( model.subdevices.begin(), model.subdevices.end(),
                              []( auto const & sub ) { return sub->s->template is< rs2::depth_sensor >(); } );
    };
    auto & model = *find_by_serial( test, serial );
    test.expand_sensor_panel( model, depth_sub( model ) );

    bool const turned_off = toggle_advanced_mode( test, serial, false );
    if( initially_on )
        IM_CHECK( toggle_advanced_mode( test, serial, true ) );
    IM_CHECK( turned_off );

    auto & reconnected = *find_by_serial( test, serial );
    test.collapse_sensor_panel( reconnected, depth_sub( reconnected ) );
}
