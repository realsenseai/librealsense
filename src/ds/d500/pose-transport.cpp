// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "pose-transport.h"

#include "d500-private.h"
#include "tracker-pose-parser.h"
#include <src/hid/hid-types.h>
#include <src/librealsense-exception.h>
#include <src/metadata.h>

#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/type/fourcc.h>

#include <cstddef>


namespace librealsense
{
    namespace
    {
        // The pose feature report (ID 8) has the power-state layout of the HID sensor reports; D0 starts tracker mode
        constexpr size_t POWER_STATE_OFFSET = offsetof( platform::REALSENSE_FEATURE_REPORT, power );

        // The camera pads the report to the smallest frame of the multiplexing node
        constexpr uint32_t MUX_POSE_WIDTH = 1024;
        constexpr uint32_t MUX_POSE_HEIGHT = 3;
    }


    hid_pose_transport::hid_pose_transport( std::shared_ptr< platform::hid_raw_device > hid )
        : _hid( std::move( hid ) )
    {
    }


    bool hid_pose_transport::has_tracker()
    {
        _hid->open();
        // D4 while off changes nothing
        bool const result = is_tracker_mode_on() || set_tracker_mode( false );
        _hid->close();
        return result;
    }


    bool hid_pose_transport::set_tracker_mode( bool on )
    {
        platform::REALSENSE_FEATURE_REPORT report = {};
        report.reportId = pose_tracker::POSE_REPORT_ID;
        report.power = on ? platform::DEVICE_POWER_D0 : platform::DEVICE_POWER_D4;
        auto const bytes = reinterpret_cast< const uint8_t * >( &report );
        return _hid->set_feature_report( { bytes, bytes + sizeof( report ) } );
    }


    bool hid_pose_transport::is_tracker_mode_on()
    {
        auto const report
            = _hid->get_feature_report( pose_tracker::POSE_REPORT_ID, sizeof( platform::REALSENSE_FEATURE_REPORT ) );
        return report.size() > POWER_STATE_OFFSET && report[POWER_STATE_OFFSET] == platform::DEVICE_POWER_D0;
    }


    void hid_pose_transport::start( report_callback callback )
    {
        _hid->open();
        try
        {
            // A host that exited without D4 leaves tracker mode on, with one old report queued: restart the session
            if( is_tracker_mode_on() )
            {
                LOG_WARNING( "Tracker mode was left on - restarting it" );
                set_tracker_mode( false );
            }
            _hid->start_reading( std::move( callback ) );
            if( ! set_tracker_mode( true ) )
                throw backend_exception( "Device refused pose start: the host IMU or a stream may run at a setting tracker "
                                         "mode does not allow" );
        }
        catch( ... )
        {
            stop();
            throw;
        }
    }


    void hid_pose_transport::stop() noexcept
    {
        // Tracker mode stays on in the firmware unless the host writes D4
        try
        {
            if( ! set_tracker_mode( false ) )
                LOG_WARNING( "Device refused pose stop" );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Pose stop failed: " << e.what() );
        }
        try
        {
            _hid->close();
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Pose HID close failed: " << e.what() );
        }
    }


    std::string hid_pose_transport::get_path() const
    {
        return _hid->get_path();
    }


    // Small, so reserved on every capture; it has no metadata block of its own
    const platform::muxed_stream mux_pose_transport::STREAM
        = { "Pose Tracking",
            ds::MUX_POSE_STREAM,
            { uint32_t( md_type::META_DATA_INTEL_POSE_ID ), uint32_t( md_type::META_DATA_INTEL_POSE_ID ), 0, false },
            { MUX_POSE_WIDTH, MUX_POSE_HEIGHT, rsutils::type::fourcc( 'G', 'R', 'E', 'Y' ), MUX_POSE_WIDTH * MUX_POSE_HEIGHT, true } };


    mux_pose_transport::mux_pose_transport( std::shared_ptr< platform::uvc_device > stream )
        : _stream( std::move( stream ) )
    {
    }


    bool mux_pose_transport::is_carried()
    {
        _stream->set_power_state( platform::D0 );  // a node powered down lists no profiles
        auto const profiles = _stream->get_profiles();
        _stream->set_power_state( platform::D3 );
        return ! profiles.empty();
    }


    void mux_pose_transport::start( report_callback callback )
    {
        try
        {
            _stream->set_power_state( platform::D0 );
            // Its rate is the carrier's; the poses come at the gyro rate
            auto const profiles = _stream->get_profiles();
            if( profiles.empty() )
                throw backend_exception( "The GMSL IR node offers no pose frames" );
            _profile = profiles.front();
            _stream->probe_and_commit(
                _profile,
                [callback]( platform::stream_profile, platform::frame_object f, std::function< void() > release )
                {
                    callback( static_cast< const uint8_t * >( f.pixels ), f.frame_size );
                    release();
                } );
            _stream->start_callbacks();  // before the stream, which would drop its first poses
            _stream->stream_on();
        }
        catch( ... )
        {
            stop();
            throw;
        }
    }


    void mux_pose_transport::stop() noexcept
    {
        try
        {
            _stream->stop_callbacks();
            _stream->close( _profile );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Pose stop failed: " << e.what() );
        }
        try
        {
            _stream->set_power_state( platform::D3 );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Pose power down failed: " << e.what() );
        }
    }


    std::string mux_pose_transport::get_path() const
    {
        return _stream->get_device_location();
    }
}
