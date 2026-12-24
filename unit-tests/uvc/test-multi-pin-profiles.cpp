// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <unit-tests/catch.h>
#include <src/platform/uvc-device.h>

using namespace librealsense::platform;

namespace
{
class profile_pin : public uvc_device
{
public:
    explicit profile_pin( std::vector< uint32_t > indexes ) : _indexes( std::move( indexes ) ) {}

    std::vector< stream_profile > get_profiles() const override
    {
        ++scans;
        std::vector< stream_profile > profiles;
        for( auto index : _indexes )
        {
            stream_profile p{};
            p.pin_index = index;
            profiles.push_back( p );
        }
        return profiles;
    }

    void probe_and_commit( stream_profile p, frame_callback, int ) override { committed.push_back( p.pin_index ); }
    void stream_on( std::function< void( const librealsense::notification & ) > ) override {}
    void start_callbacks() override {}
    void stop_callbacks() override {}
    void close( stream_profile ) override {}
    void set_power_state( power_state ) override {}
    power_state get_power_state() const override { return D0; }
    void init_xu( const extension_unit & ) override {}
    bool set_xu( const extension_unit &, uint8_t, const uint8_t *, int ) override { return false; }
    bool get_xu( const extension_unit &, uint8_t, uint8_t *, int ) const override { return false; }
    control_range get_xu_range( const extension_unit &, uint8_t, int ) const override { return {}; }
    bool get_pu( rs2_option, int32_t & ) const override { return false; }
    bool set_pu( rs2_option, int32_t ) override { return false; }
    control_range get_pu_range( rs2_option ) const override { return {}; }
    void lock() const override {}
    void unlock() const override {}
    std::string get_device_location() const override { return {}; }
    usb_spec get_usb_specification() const override { return {}; }
    bool is_platform_jetson() const override { return false; }

    mutable int scans = 0;
    std::vector< uint32_t > committed;

private:
    std::vector< uint32_t > _indexes;
};
}  // namespace

TEST_CASE( "Multi-pin startup scans each backend once and preserves native routes", "[uvc]" )
{
    auto first = std::make_shared< profile_pin >( std::vector< uint32_t >{ 0, 2 } );
    auto empty = std::make_shared< profile_pin >( std::vector< uint32_t >{} );
    auto last = std::make_shared< profile_pin >( std::vector< uint32_t >{ 0, 4 } );
    multi_pins_uvc_device device( { first, empty, last } );

    for( int scan = 1; scan <= 2; ++scan )
    {
        auto const profiles = device.get_profiles();
        CHECK( first->scans == scan );
        CHECK( empty->scans == scan );
        CHECK( last->scans == scan );
        REQUIRE( profiles.size() == 4 );
        CHECK( profiles[0].pin_index == 0 );
        CHECK( profiles[1].pin_index == 2 );
        CHECK( profiles[2].pin_index == 10 );
        CHECK( profiles[3].pin_index == 14 );
        for( auto const & p : profiles )
            device.probe_and_commit( p, {}, 4 );
        CHECK( first->committed == std::vector< uint32_t >{ 0, 2 } );
        CHECK( empty->committed.empty() );
        CHECK( last->committed == std::vector< uint32_t >{ 0, 4 } );
        first->committed.clear();
        last->committed.clear();
    }
}
