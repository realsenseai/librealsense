// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:static!

#include <unit-tests/catch.h>
#include <src/ds/d500/d500-device.h>
#include <src/ds/d500/d500-info.h>
#include <src/ds/d500/d500-options.h>
#include <src/ds/d500/d500-private.h>
#include <src/platform/uvc-device.h>

#ifdef RS2_USE_V4L2_BACKEND
#include <src/linux/v4l-product-ids.h>
#endif

#include <limits>

using namespace librealsense;

namespace
{
    // Entirely synthetic firmware responses; no camera or backend is opened.
    class recording_uvc : public platform::uvc_device
    {
    public:
        mutable int reads = 0;
        mutable int ranges = 0;
        int writes = 0;
        int power_changes = 0;
        uint8_t mode = RS2_PASSIVE_DEPTH_MODE_DISABLED;
        platform::control_range mode_range = { 0, 2, 1, 0 };
        bool range_query_fails = false;

        void probe_and_commit( platform::stream_profile, platform::frame_callback, int ) override {}
        void stream_on( std::function< void( const notification & ) > ) override {}
        void start_callbacks() override {}
        void stop_callbacks() override {}
        void close( platform::stream_profile ) override {}
        void set_power_state( platform::power_state ) override { ++power_changes; }
        platform::power_state get_power_state() const override { return platform::D3; }
        void init_xu( const platform::extension_unit & ) override {}
        bool set_xu( const platform::extension_unit &, uint8_t, const uint8_t * data, int ) override
        {
            ++writes;
            mode = *data;
            return true;
        }
        bool get_xu( const platform::extension_unit &, uint8_t, uint8_t * data, int ) const override
        {
            ++reads;
            *data = mode;
            return true;
        }
        platform::control_range get_xu_range( const platform::extension_unit &, uint8_t, int ) const override
        {
            ++ranges;
            if( range_query_fails )
                throw invalid_value_exception( "Control not published" );
            return mode_range;
        }
        bool get_pu( rs2_option, int32_t & ) const override { return false; }
        bool set_pu( rs2_option, int32_t ) override { return false; }
        platform::control_range get_pu_range( rs2_option ) const override { return {}; }
        std::vector< platform::stream_profile > get_profiles() const override { return {}; }
        void lock() const override {}
        void unlock() const override {}
        std::string get_device_location() const override { return "synthetic"; }
        platform::usb_spec get_usb_specification() const override { return platform::usb3_type; }
        bool is_platform_jetson() const override { return false; }
    };

    const std::map< float, std::string > mode_names = { { 0.f, "Disabled" }, { 1.f, "Alternating" }, { 2.f, "Full" } };

    struct firmware_controls : d500_device
    {
        using d500_device::is_xu_published;
        using d500_device::parse_device_capabilities;
    };
}

TEST_CASE( "D535 Passive is a fixed dual RGB D500 SKU", "[d535-passive]" )
{
    auto const pid = ds::D535_2C_PASSIVE_PID;
    CHECK( pid == 0x0c0a );
    CHECK( ds::rs500_sku_pid.count( pid ) == 1 );
    CHECK( ds::d5x5_family_pids.count( pid ) == 1 );
    CHECK( ds::is_dual_rgb_pid( pid ) );
    CHECK( ds::rs500_sku_names.at( pid ) == "RealSense D535 Passive Dual RGB" );
    CHECK( ds::d500_projector_temperature_pids.count( pid ) == 0 );
    CHECK( ds::d5x5_dual_rgb_mode_pids.count( pid ) == 0 );
    CHECK( ds::nn_upload_pids.count( pid ) == 0 );

    // Existing active 2C and configurable prototype SKUs retain their capabilities.
    for( auto active : { ds::D535_2C_PID, ds::D585_2C_PID, ds::D585_2C_PROTO_PID } )
    {
        CHECK( ds::rs500_sku_pid.count( active ) == 1 );
        CHECK( ds::is_dual_rgb_pid( active ) );
        CHECK( ds::d500_projector_temperature_pids.count( active ) == 1 );
        CHECK( ds::d5x5_dual_rgb_mode_pids.count( active ) == 1 );
    }
}

TEST_CASE( "D535 Passive discovery selects the matching monitor interface", "[d535-passive]" )
{
    platform::uvc_device_info depth;
    depth.vid = 0x38e5;
    depth.pid = ds::D535_2C_PASSIVE_PID;
    depth.mi = 0;
    depth.unique_id = "synthetic-passive";
    depth.id = "synthetic-depth";

    platform::usb_device_info monitor;
    monitor.vid = depth.vid;
    monitor.pid = depth.pid;
    monitor.mi = 6;
    monitor.unique_id = depth.unique_id;

    auto wrong_interface = monitor;
    wrong_interface.mi = 5;
    auto other_device = monitor;
    other_device.unique_id = "synthetic-other";
    platform::backend_device_group group;
    group.uvc_devices.push_back( depth );
    group.usb_devices = { wrong_interface, other_device, monitor };

    // Discovery consumes only these supplied descriptors; no context/backend or device query exists.
    auto infos = d500_info::pick_d500_devices( nullptr, group );
    REQUIRE( infos.size() == 1 );
    auto const & selected = infos.front()->get_group();
    REQUIRE( selected.uvc_devices.size() == 1 );
    CHECK( selected.uvc_devices.front().pid == ds::D535_2C_PASSIVE_PID );
    REQUIRE( selected.usb_devices.size() == 1 );
    CHECK( selected.usb_devices.front().mi == 6 );
    CHECK( selected.usb_devices.front().unique_id == depth.unique_id );
    CHECK( group.usb_devices.size() == 2 );
}

#ifdef RS2_USE_V4L2_BACKEND
TEST_CASE( "V4L2 recognizes D535 Passive as D500 without broadening the PID range", "[d535-passive]" )
{
    CHECK( is_d5xx_product_line( ds::D535_2C_PASSIVE_PID ) );
    CHECK( is_d5xx_mapping_interface( ds::D535_2C_PASSIVE_PID, 11 ) );
    CHECK_FALSE( is_d5xx_mapping_interface( ds::D535_2C_PASSIVE_PID, 0 ) );
    CHECK_FALSE( is_d5xx_mapping_interface( ds::D535_2C_PASSIVE_PID, 13 ) );
    CHECK_FALSE( is_d5xx_product_line( 0x0c09 ) );
    CHECK_FALSE( is_d5xx_product_line( 0x0c0b ) );
}
#endif

TEST_CASE( "Projector capabilities come from firmware GVD", "[d535-passive]" )
{
    std::vector< uint8_t > gvd( 1024, 0 );
    CHECK( ( firmware_controls::parse_device_capabilities( gvd ) & ds::ds_caps::CAP_ACTIVE_PROJECTOR )
           == ds::ds_caps::CAP_UNDEFINED );
    gvd[ds::d500_gvd_offsets::active_projector] = 1;
    CHECK( ( firmware_controls::parse_device_capabilities( gvd ) & ds::ds_caps::CAP_ACTIVE_PROJECTOR )
           == ds::ds_caps::CAP_ACTIVE_PROJECTOR );
    gvd[ds::d500_gvd_offsets::active_projector] = 0;
    gvd[ds::d500_gvd_offsets::rgb_sensor] = 1;
    gvd[ds::d500_gvd_offsets::imu_sensor] = 1;
    auto const caps = firmware_controls::parse_device_capabilities( gvd );
    CHECK( ( caps & ds::ds_caps::CAP_ACTIVE_PROJECTOR ) == ds::ds_caps::CAP_UNDEFINED );
    CHECK( ( caps & ds::ds_caps::CAP_RGB_SENSOR ) == ds::ds_caps::CAP_RGB_SENSOR );
    CHECK( ( caps & ds::ds_caps::CAP_IMU_SENSOR ) == ds::ds_caps::CAP_IMU_SENSOR );
}

TEST_CASE( "Passive Depth is available only when firmware publishes the XU", "[d535-passive]" )
{
    auto transport = std::make_shared< recording_uvc >();
    auto raw = std::make_shared< uvc_sensor >( "Synthetic depth", transport, nullptr, nullptr );
    auto published = [&] {
        return firmware_controls::is_xu_published( raw, ds::depth_xu, ds::d500_xu_id::PASSIVE_DEPTH,
                                                  sizeof( uint8_t ), RS2_OPTION_PASSIVE_DEPTH_MODE );
    };
    transport->mode_range = { 2, 2, 1, 2 };
    CHECK( published() );
    transport->mode_range = { 0, 0, 0, 0 };
    CHECK_FALSE( published() );
    transport->range_query_fails = true;
    CHECK_FALSE( published() );
    CHECK( transport->writes == 0 );
}

TEST_CASE( "Firmware single-value Passive Depth is read-only", "[d535-passive]" )
{
    auto transport = std::make_shared< recording_uvc >();
    transport->mode = RS2_PASSIVE_DEPTH_MODE_FULL;
    transport->mode_range = { 2, 2, 1, 2 };
    {
        auto raw = std::make_shared< uvc_sensor >( "Synthetic depth", transport, nullptr, nullptr );
        auto mode = std::make_shared< passive_depth_mode_option >( raw, mode_names );
        option & public_option = *mode;
        CHECK( public_option.is_enabled() );
        CHECK( public_option.is_read_only() );
        CHECK( public_option.query() == RS2_PASSIVE_DEPTH_MODE_FULL );
        CHECK( mode->is_full_passive() );
        CHECK( std::string( public_option.get_value_description( 2.f ) ) == "Full" );
        auto const range = public_option.get_range();
        CHECK( range.min == 2.f );
        CHECK( range.max == 2.f );
        CHECK( range.def == 2.f );
        CHECK( range.step == 1.f );

        int recorded_writes = 0;
        public_option.enable_recording( [&]( const option & ) { ++recorded_writes; } );
        for( float value : { -1.f, 0.f, 1.f, 2.f, 3.f,
                            std::numeric_limits< float >::quiet_NaN(),
                            std::numeric_limits< float >::infinity() } )
            CHECK_THROWS_AS( public_option.set( value ), not_implemented_exception );
        CHECK( recorded_writes == 0 );
        CHECK( public_option.query() == 2.f );

        colored_ir_ae_policy_option ae_policy( raw, {}, mode );
        CHECK_THROWS_AS( ae_policy.set( RS2_COLORED_IR_AUTO_EXPOSURE_HYBRID ), invalid_value_exception );

        // Readback and the range follow changed firmware responses, rather than a PID-selected constant.
        transport->mode = RS2_PASSIVE_DEPTH_MODE_ALTERNATING;
        transport->mode_range = { 0, 2, 1, 0 };
        CHECK( public_option.query() == RS2_PASSIVE_DEPTH_MODE_ALTERNATING );
        CHECK( public_option.get_range().min == 0.f );
        CHECK_FALSE( public_option.is_read_only() );
    }
    // Includes option and sensor destruction: cleanup must not restore a saved active mode.
    CHECK( transport->reads > 0 );
    CHECK( transport->ranges > 0 );
    CHECK( transport->writes == 0 );
}

TEST_CASE( "Existing dual RGB passive mode still uses its firmware control", "[d535-passive]" )
{
    auto transport = std::make_shared< recording_uvc >();
    auto raw = std::make_shared< uvc_sensor >( "Synthetic active depth", transport, nullptr, nullptr );
    passive_depth_mode_option mode( raw, mode_names );
    CHECK( transport->reads == 1 );
    CHECK_FALSE( mode.is_full_passive() );
    CHECK_FALSE( mode.is_read_only() );
    auto const previous_ranges = transport->ranges;
    CHECK( mode.get_range().max == 2.f );
    CHECK( transport->ranges == previous_ranges + 1 );
    CHECK_NOTHROW( mode.set( RS2_PASSIVE_DEPTH_MODE_FULL ) );
    CHECK( transport->writes == 1 );
    CHECK( mode.is_full_passive() );
    CHECK( mode.query() == RS2_PASSIVE_DEPTH_MODE_FULL );
    CHECK_NOTHROW( mode.set( RS2_PASSIVE_DEPTH_MODE_DISABLED ) );
    CHECK( transport->writes == 2 );
    CHECK_FALSE( mode.is_full_passive() );
    CHECK( mode.query() == RS2_PASSIVE_DEPTH_MODE_DISABLED );
}
