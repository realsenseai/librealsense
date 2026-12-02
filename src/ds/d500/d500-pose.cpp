// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "d500-pose.h"

#include "d500-info.h"
#include "d500-private.h"
#include <src/backend.h>
#include <src/core/pose-frame.h>
#include <src/core/time-service.h>
#include <src/metadata-parser.h>
#include <src/stream.h>

#include <rsutils/string/from.h>

#include <algorithm>
#include <chrono>
#include <cstring>


namespace librealsense
{
    namespace
    {
        constexpr uint16_t POSE_HID_USAGE_PAGE = 0xFF00;

        // Feature report of the pose (ID 4): the power-state layout of the HID sensor reports, D0 starts tracker mode
        constexpr size_t POSE_FEATURE_REPORT_SIZE = 9;
        constexpr size_t POSE_FEATURE_POWER_STATE_OFFSET = 3;
        constexpr uint8_t POWER_STATE_D0 = 0x02;
        constexpr uint8_t POWER_STATE_D4 = 0x06;

        // The firmware sends a report per gyro sample from the start of tracker mode, state-only until RUNNING
        constexpr std::chrono::milliseconds FIRST_REPORT_TIMEOUT( 3000 );

        // The only profiles tracker mode streams to the host besides the pose
        constexpr uint32_t TRACKER_WIDTH = 848, TRACKER_HEIGHT = 480, TRACKER_FPS = 30;

        // Pose timestamps are microseconds on the device clock. Whether they share the clock of the color and depth
        // UVC timestamps (and global time) is still open, so they go out as hardware-clock milliseconds.
        void set_pose_timestamp( frame_additional_data & data, uint64_t timestamp_us )
        {
            data.timestamp = timestamp_us * 1e-3;
            data.timestamp_domain = RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK;
        }

        bool is_motion( rs2_stream s ) { return s == RS2_STREAM_ACCEL || s == RS2_STREAM_GYRO || s == RS2_STREAM_GPIO; }
    }


    d500_pose::d500_pose( std::shared_ptr< const d500_info > const & dev_info )
        : device( dev_info )
        , d500_device( dev_info )
        , _pose_stream( new stream( RS2_STREAM_POSE ) )
    {
        // Over GMSL the firmware has no pose transport yet
        auto const & uvc_devices = dev_info->get_group().uvc_devices;
        if( _is_mipi_device || uvc_devices.empty() )
            return;
        // In dual RGB mode the tracker accepts tracker mode but sends no pose
        if( ds::is_dual_rgb_pid( uvc_devices.front().pid ) )
        {
            LOG_DEBUG( "Dual RGB mode has no tracker pose - pose sensor not created" );
            return;
        }

        auto hid = get_backend()->create_hid_raw_device( uvc_devices.front(), POSE_HID_USAGE_PAGE );
        if( ! hid )
        {
            LOG_DEBUG( "No tracker pose HID collection - pose sensor not created" );
            return;
        }

        auto sensor = std::make_shared< d500_pose_sensor >( this, hid );
        try
        {
            // A firmware without the tracker stalls every write of the pose report; D4 while off changes nothing
            hid->open();
            bool const has_tracker = sensor->is_tracker_mode_on() || sensor->set_tracker_mode( false );
            hid->close();
            if( ! has_tracker )
            {
                LOG_INFO( "Firmware has no pose tracker - pose sensor not created" );
                return;
            }
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Pose sensor not created: " << e.what() );
            return;
        }

        _pose_sensor = sensor;
        // The pose origin is the depth origin, in the same axes after the parser's conversion
        register_stream_to_extrinsic_group( *_pose_stream, 0 );

        for( size_t i = 0; i < get_sensors_count(); ++i )
            if( auto other = dynamic_cast< synthetic_sensor * >( &get_sensor( i ) ) )
                other->set_open_check( [this]( const stream_profiles & requests ) { check_other_open( requests ); } );
    }


    bool d500_pose::is_pose_opened() const
    {
        return _pose_sensor && _pose_sensor->is_opened();
    }


    void d500_pose::add_pose_stream_if_present( std::vector< std::shared_ptr< stream_interface > > & streams ) const
    {
        if( _pose_sensor )
            streams.push_back( _pose_stream );
    }


    // The firmware starts tracker mode only while no other stream runs, and color and depth started in tracker mode stop
    // sending when it ends, until the host restarts them: close them here, to reopen and restart once the mode changed
    std::vector< d500_pose::paused_sensor > d500_pose::pause_other_streams( bool pose_starting )
    {
        std::vector< paused_sensor > paused;
        for( size_t i = 0; i < get_sensors_count(); ++i )
        {
            auto & s = get_sensor( i );
            auto base = dynamic_cast< sensor_base * >( &s );
            if( &s == _pose_sensor.get() || ! base || ! base->is_opened() )
                continue;
            auto const active = s.get_active_streams();
            auto const has = [&]( bool ( *match )( rs2_stream ) )
            { return std::any_of( active.begin(), active.end(), [&]( std::shared_ptr< stream_profile_interface > const & p )
                                  { return match( p->get_stream_type() ); } ); };
            if( has( []( rs2_stream t ) { return t == RS2_STREAM_POSE; } ) )
                continue;  // the Perception sensor, opening or closing the pose
            auto synthetic = dynamic_cast< synthetic_sensor * >( &s );
            bool const derived = has( is_derived_stream );
            if( ! synthetic || derived )
            {
                if( pose_starting )
                    throw wrong_api_call_sequence_exception( rsutils::string::from()
                                                             << "Start pose before " << s.get_info( RS2_CAMERA_INFO_NAME )
                                                             << " streams" );
                LOG_WARNING( s.get_info( RS2_CAMERA_INFO_NAME ) << " sends nothing after the pose stops, until restarted" );
                continue;
            }
            if( pose_starting )
                check_tracker_profiles( active );
            paused.push_back( { synthetic, active, s.is_streaming() ? s.get_frames_callback() : nullptr } );
        }

        for( size_t i = 0; i < paused.size(); ++i )
        {
            try
            {
                if( paused[i].callback )
                    paused[i].sensor->stop();
                paused[i].sensor->close();
            }
            catch( ... )
            {
                paused.resize( i );
                resume( paused );
                throw;
            }
        }
        if( ! paused.empty() )
            LOG_INFO( "Restarting " << paused.size() << " sensor(s) to turn tracker mode " << ( pose_starting ? "on" : "off" ) );
        return paused;
    }


    void d500_pose::resume( std::vector< paused_sensor > const & paused )
    {
        for( auto const & p : paused )
        {
            try
            {
                p.sensor->open( p.profiles );
                if( p.callback )
                    p.sensor->start( p.callback );
            }
            catch( std::exception const & e )
            {
                LOG_ERROR( "Failed to restart " << p.sensor->get_info( RS2_CAMERA_INFO_NAME ) << ": " << e.what() );
            }
        }
    }


    // In tracker mode the firmware refuses other profiles with no error, only no frames
    void d500_pose::check_tracker_profiles( const stream_profiles & profiles ) const
    {
        for( auto const & p : profiles )
        {
            auto const type = p->get_stream_type();
            if( is_motion( type ) )
                throw wrong_api_call_sequence_exception( "Pose and IMU streams can't run together" );
            if( type == RS2_STREAM_INFRARED )
                throw invalid_value_exception( "Infrared can't stream while the pose is on" );
            if( type == RS2_STREAM_COLOR || type == RS2_STREAM_DEPTH )
            {
                auto vp = std::dynamic_pointer_cast< video_stream_profile_interface >( p );
                if( ! vp || vp->get_width() != TRACKER_WIDTH || vp->get_height() != TRACKER_HEIGHT
                    || p->get_framerate() != TRACKER_FPS || ( type == RS2_STREAM_DEPTH && p->get_format() != RS2_FORMAT_Z16 ) )
                    throw invalid_value_exception( rsutils::string::from()
                                                   << "While the pose is on, " << get_string( type ) << " streams only "
                                                   << TRACKER_WIDTH << "x" << TRACKER_HEIGHT << "@" << TRACKER_FPS
                                                   << ( type == RS2_STREAM_DEPTH ? " Z16" : "" ) );
            }
        }
    }


    void d500_pose::check_other_open( const stream_profiles & requests ) const
    {
        if( ! is_pose_opened() )
            return;
        check_tracker_profiles( requests );
        for( auto const & p : requests )
            if( is_derived_stream( p->get_stream_type() ) )
                LOG_WARNING( "The first " << get_string( p->get_stream_type() )
                                          << " open in a pose session restarts the tracker from the origin" );
    }


    d500_pose_sensor::d500_pose_sensor( d500_pose * owner, std::shared_ptr< platform::hid_raw_device > hid )
        : sensor_base( "Pose", owner )
        , _owner( owner )
        , _hid( std::move( hid ) )
    {
        for( auto key : { RS2_FRAME_METADATA_FRAME_COUNTER,
                          RS2_FRAME_METADATA_FRAME_TIMESTAMP,
                          RS2_FRAME_METADATA_TRACKER_STATE,
                          RS2_FRAME_METADATA_TRACKER_ERROR,
                          RS2_FRAME_METADATA_TRACKER_RESET_COUNT } )
            register_metadata( key, std::make_shared< md_array_parser >( key ) );
        register_info( RS2_CAMERA_INFO_PHYSICAL_PORT, _hid->get_path() );
    }


    d500_pose_sensor::~d500_pose_sensor()
    {
        // Tracker mode stays on in the firmware unless the host writes D4
        if( _is_opened )
            close_hid();
    }


    stream_profiles d500_pose_sensor::init_stream_profiles()
    {
        auto profile = std::make_shared< pose_stream_profile >();
        profile->set_format( RS2_FORMAT_6DOF );
        profile->set_framerate( POSE_FPS );
        profile->set_stream_type( RS2_STREAM_POSE );
        profile->tag_profile( profile_tag::PROFILE_TAG_SUPERSET );
        assign_stream( _owner->_pose_stream, profile );
        _raw_profiles = { profile };
        return _raw_profiles;
    }


    bool d500_pose_sensor::set_tracker_mode( bool on )
    {
        std::vector< uint8_t > report( POSE_FEATURE_REPORT_SIZE, 0 );
        report[0] = pose_tracker::POSE_REPORT_ID;
        report[POSE_FEATURE_POWER_STATE_OFFSET] = on ? POWER_STATE_D0 : POWER_STATE_D4;
        return _hid->set_feature_report( report );
    }


    bool d500_pose_sensor::is_tracker_mode_on()
    {
        auto const report = _hid->get_feature_report( pose_tracker::POSE_REPORT_ID, POSE_FEATURE_REPORT_SIZE );
        return report.size() > POSE_FEATURE_POWER_STATE_OFFSET && report[POSE_FEATURE_POWER_STATE_OFFSET] == POWER_STATE_D0;
    }


    void d500_pose_sensor::open( const stream_profiles & requests )
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "open(...) failed: pose sensor is streaming" );
        if( _is_opened )
            throw wrong_api_call_sequence_exception( "open(...) failed: pose sensor is already open" );
        if( requests.size() != 1 || requests.front()->get_stream_type() != RS2_STREAM_POSE )
            throw invalid_value_exception( "The pose sensor streams one pose profile" );
        auto const paused = _owner->pause_other_streams( true );

        // D0 here and not at start(): the firmware refuses color and depth opens made before tracker mode, and
        // the pipeline opens every sensor before it starts any (the pose first)
        try
        {
            _hid->open();
            // A host that exited without D4 leaves tracker mode on, with one old report queued: restart the session
            if( is_tracker_mode_on() )
            {
                LOG_WARNING( "Tracker mode was left on - restarting it" );
                set_tracker_mode( false );
            }
            _sequence.reset();
            _got_report = false;
            _hid->start_reading( [this]( const uint8_t * data, size_t size ) { on_report( data, size ); } );
            if( ! set_tracker_mode( true ) )
                throw backend_exception( "Device refused pose start" );

            std::unique_lock< std::mutex > lock( _first_report_mutex );
            if( ! _first_report_cv.wait_for( lock, FIRST_REPORT_TIMEOUT, [this] { return _got_report; } ) )
                throw backend_exception( "Tracker started but sent no pose" );
        }
        catch( ... )
        {
            close_hid();
            d500_pose::resume( paused );
            throw;
        }
        _active_profile = requests.front();
        _is_opened = true;
        set_active_streams( requests );
        d500_pose::resume( paused );
    }


    void d500_pose_sensor::close()
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "close() failed: pose sensor is streaming" );
        if( ! _is_opened )
            throw wrong_api_call_sequence_exception( "close() failed: pose sensor was not opened" );
        auto const paused = _owner->pause_other_streams( false );
        close_hid();
        _is_opened = false;
        set_active_streams( {} );
        d500_pose::resume( paused );
        if( _sequence.dropped() || _bad_reports )
            LOG_INFO( "Pose session: " << _sequence.dropped() << " poses dropped by the device, " << _bad_reports
                                       << " bad reports" );
    }


    void d500_pose_sensor::close_hid() noexcept
    {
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


    void d500_pose_sensor::start( rs2_frame_callback_sptr callback )
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "start(...) failed: pose sensor is already streaming" );
        if( ! _is_opened )
            throw wrong_api_call_sequence_exception( "start(...) failed: pose sensor was not opened" );
        _source.init( _metadata_parsers );
        _source.set_sensor( _source_owner ? _source_owner->shared_from_this() : shared_from_this() );
        _source.set_callback( callback );
        raise_on_before_streaming_changes( true );
        _is_streaming = true;
    }


    void d500_pose_sensor::stop()
    {
        if( ! _is_streaming )
            throw wrong_api_call_sequence_exception( "stop() failed: pose sensor is not streaming" );
        _is_streaming = false;
        raise_on_before_streaming_changes( false );
        _source.flush();
        _source.reset();
    }


    void d500_pose_sensor::on_report( const uint8_t * data, size_t size )
    {
        pose_tracker::tracker_pose pose;
        auto const status = pose_tracker::parse_pose_report( data, size, pose );
        if( status != pose_tracker::parse_status::ok )
        {
            ++_bad_reports;
            bool & logged = _logged_errors[int( status )];
            if( ! logged )
                LOG_WARNING( "Pose report dropped: " << pose_tracker::to_string( status ) << " (logged once)" );
            logged = true;
            return;
        }
        _sequence.update( pose.sequence );
        if( ! _got_report )
        {
            std::lock_guard< std::mutex > lock( _first_report_mutex );
            _got_report = true;
            _first_report_cv.notify_all();
        }
        if( _is_streaming )
            publish( pose );
    }


    void d500_pose_sensor::publish( const pose_tracker::tracker_pose & pose )
    {
        metadata_array md = {};
        auto set = [&]( rs2_frame_metadata_value key, rs2_metadata_type value ) { md[key] = { true, value }; };
        set( RS2_FRAME_METADATA_FRAME_COUNTER, pose.sequence );
        set( RS2_FRAME_METADATA_FRAME_TIMESTAMP, rs2_metadata_type( pose.timestamp_us ) );
        set( RS2_FRAME_METADATA_TRACKER_STATE, pose.state );
        set( RS2_FRAME_METADATA_TRACKER_ERROR, pose.error );
        set( RS2_FRAME_METADATA_TRACKER_RESET_COUNT, pose.reset_count );

        frame_additional_data data( md );
        set_pose_timestamp( data, pose.timestamp_us );
        data.frame_number = pose.sequence;
        data.system_time = data.backend_timestamp = time_service::get_time();
        auto const domain = data.timestamp_domain;

        frame_holder frame = _source.alloc_frame( { RS2_STREAM_POSE, 0, RS2_EXTENSION_POSE_FRAME },
                                                  sizeof( pose_frame::pose_info ) + sizeof( pose_frame::pose_covariance ),
                                                  std::move( data ),
                                                  true );
        if( ! frame )
        {
            LOG_DEBUG( "Pose frame " << pose.sequence << " dropped: no frame available" );
            return;
        }

        pose_frame::pose_info info = {};
        info.translation = pose.translation;
        info.velocity = pose.velocity;
        info.rotation = pose.rotation;
        info.angular_velocity = pose.angular_velocity;
        info.tracker_confidence = pose_tracker::to_rs2_confidence( pose.confidence );
        pose_frame::pose_covariance cov = {};
        cov.valid = pose.covariance_valid;
        static_assert( sizeof( cov.pose ) == sizeof( pose.pose_covariance ), "covariance size mismatch" );
        std::memcpy( cov.pose, pose.pose_covariance, sizeof( cov.pose ) );

        auto dst = const_cast< uint8_t * >( frame->get_frame_data() );
        std::memcpy( dst, &info, sizeof( info ) );
        std::memcpy( dst + sizeof( info ), &cov, sizeof( cov ) );
        frame->set_stream( _active_profile );
        frame->set_timestamp_domain( domain );
        _source.invoke_callback( std::move( frame ) );
    }
}
