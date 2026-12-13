// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "d500-pose.h"

#include "d500-info.h"
#include "d500-private.h"
#include "environment.h"
#include <src/backend.h>
#include <src/core/pose-frame.h>
#include <src/core/time-service.h>
#include <src/hid/hid-types.h>
#include <src/metadata-parser.h>
#include <src/stream.h>

#include <chrono>
#include <cstddef>
#include <cstring>


namespace librealsense
{
    namespace
    {
        // The firmware has more than one collection on this vendor page (the health monitor is usage 1); the pose
        // collection is usage 4
        constexpr uint16_t POSE_HID_USAGE_PAGE = 0xFF00;
        constexpr uint16_t POSE_HID_USAGE = 0x04;

        // The pose feature report (ID 8) has the power-state layout of the HID sensor reports; D0 starts tracker mode
        constexpr size_t POWER_STATE_OFFSET = offsetof( platform::REALSENSE_FEATURE_REPORT, power );

        // The firmware sends a report per gyro sample from the start of tracker mode, state-only until RUNNING
        constexpr std::chrono::milliseconds FIRST_REPORT_TIMEOUT( 3000 );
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
        // Dual RGB has no tracker mode yet, but its firmware serves the pose collection and accepts the pose report.
        // Remove this check once only a firmware that serves the collection where tracker mode works is supported.
        if( ds::is_dual_rgb_pid( uvc_devices.front().pid ) )
        {
            LOG_DEBUG( "Dual RGB mode has no tracker pose - pose sensor not created" );
            return;
        }

        auto hid = get_backend()->create_hid_raw_device( uvc_devices.front(), POSE_HID_USAGE_PAGE, POSE_HID_USAGE );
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
        // The group alone leaves no path in the extrinsics graph, so get_extrinsics_to() would throw
        environment::get_instance().get_extrinsics_graph().register_same_extrinsics( *_depth_stream, *_pose_stream );
    }


    void d500_pose::add_pose_stream_if_present( std::vector< std::shared_ptr< stream_interface > > & streams ) const
    {
        if( _pose_sensor )
            streams.push_back( _pose_stream );
    }


    d500_pose_sensor::d500_pose_sensor( d500_pose * owner, std::shared_ptr< platform::hid_raw_device > hid )
        : raw_sensor_base( "Pose", owner )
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
        return { profile };
    }


    bool d500_pose_sensor::set_tracker_mode( bool on )
    {
        platform::REALSENSE_FEATURE_REPORT report = {};
        report.reportId = pose_tracker::POSE_REPORT_ID;
        report.power = on ? platform::DEVICE_POWER_D0 : platform::DEVICE_POWER_D4;
        auto const bytes = reinterpret_cast< const uint8_t * >( &report );
        return _hid->set_feature_report( { bytes, bytes + sizeof( report ) } );
    }


    bool d500_pose_sensor::is_tracker_mode_on()
    {
        auto const report
            = _hid->get_feature_report( pose_tracker::POSE_REPORT_ID, sizeof( platform::REALSENSE_FEATURE_REPORT ) );
        return report.size() > POWER_STATE_OFFSET && report[POWER_STATE_OFFSET] == platform::DEVICE_POWER_D0;
    }


    void d500_pose_sensor::open( const stream_profiles & requests )
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "open(...) failed: pose sensor is streaming" );
        if( _is_opened )
            throw wrong_api_call_sequence_exception( "open(...) failed: pose sensor is already open" );
        if( requests.size() != 1 || requests.front()->get_stream_type() != RS2_STREAM_POSE )
            throw invalid_value_exception( "The pose sensor streams one pose profile" );

        // D0 here and not at start(): the firmware refuses color and depth opens made before tracker mode, and
        // the pipeline opens every sensor before it starts any (the pose first)
        _hid->open();
        try
        {
            // A host that exited without D4 leaves tracker mode on, with one old report queued: restart the session
            if( is_tracker_mode_on() )
            {
                LOG_WARNING( "Tracker mode was left on - restarting it" );
                set_tracker_mode( false );
            }
            _sequence.reset();
            _bad_reports = 0;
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
            throw;
        }
        _active_profile = requests.front();
        _is_opened = true;
        set_active_streams( requests );
    }


    void d500_pose_sensor::close()
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "close() failed: pose sensor is streaming" );
        if( ! _is_opened )
            throw wrong_api_call_sequence_exception( "close() failed: pose sensor was not opened" );
        close_hid();
        _is_opened = false;
        set_active_streams( {} );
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
        {
            std::lock_guard< std::mutex > lock( _publish_mutex );
            _is_streaming = false;
        }
        raise_on_before_streaming_changes( false );
        _source.flush();
        _source.reset();
    }


    void d500_pose_sensor::on_report( const uint8_t * data, size_t size )
    {
        // On Linux the hidraw node also carries the reports of the other collections (e.g. health): not pose errors
        if( data && size && data[0] != pose_tracker::POSE_REPORT_ID )
            return;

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
        std::lock_guard< std::mutex > lock( _publish_mutex );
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
        // Device-clock microseconds; whether that clock is the one of the color and depth timestamps is still open
        data.timestamp = pose.timestamp_us * 1e-3;
        data.timestamp_domain = RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK;
        data.frame_number = pose.sequence;
        data.system_time = data.backend_timestamp = time_service::get_time();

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
        _source.invoke_callback( std::move( frame ) );
    }


    uvc_and_pose_sensor::uvc_and_pose_sensor( std::shared_ptr< uvc_sensor > uvc,
                                              std::shared_ptr< d500_pose_sensor > pose,
                                              device * owner )
        : raw_sensor_base( uvc->get_info( RS2_CAMERA_INFO_NAME ), owner )
        , _uvc( std::move( uvc ) )
        , _pose( std::move( pose ) )
    {
        _incremental_streams = true;   // the pose is added to and closed apart from the UVC streams
    }


    stream_profiles uvc_and_pose_sensor::init_stream_profiles()
    {
        // The synthetic sensor gave its format and stream maps to this sensor; the UVC sensor needs them
        _uvc->get_fourcc_to_rs2_format_map() = get_fourcc_to_rs2_format_map();
        _uvc->get_fourcc_to_rs2_stream_map() = get_fourcc_to_rs2_stream_map();
        auto profiles = _uvc->get_stream_profiles();
        auto const pose = _pose->get_stream_profiles();
        profiles.insert( profiles.end(), pose.begin(), pose.end() );
        return profiles;
    }


    void uvc_and_pose_sensor::join( raw_sensor_base & part, const stream_profiles & requests )
    {
        bool const was_open = part.is_opened();
        part.set_source_owner( _source_owner );   // frames go out as the synthetic sensor's
        part.open( requests );
        if( _is_streaming && ! was_open )
            part.start( _callback );
    }


    void uvc_and_pose_sensor::open( const stream_profiles & requests )
    {
        stream_profiles pose, uvc;
        for( auto const & p : requests )
            ( p->get_stream_type() == RS2_STREAM_POSE ? pose : uvc ).push_back( p );
        // The pose first: the camera opens the other streams in tracker mode only once it is on
        if( ! pose.empty() )
            join( *_pose, pose );
        try
        {
            if( ! uvc.empty() )
                join( *_uvc, uvc );
        }
        catch( ... )
        {
            if( ! pose.empty() )
                close_streams( pose );
            throw;
        }
        update_active_streams();
    }


    void uvc_and_pose_sensor::close()
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "close() failed: the sensor is streaming" );
        if( ! _is_opened )
            throw wrong_api_call_sequence_exception( "close() failed: the sensor is not open" );
        if( _pose->is_opened() )
            _pose->close();
        if( _uvc->is_opened() )
            _uvc->close();
        update_active_streams();
    }


    void uvc_and_pose_sensor::close_streams( const stream_profiles & profiles )
    {
        stream_profiles pose, uvc;
        for( auto const & p : profiles )
            ( p->get_stream_type() == RS2_STREAM_POSE ? pose : uvc ).push_back( p );
        auto close_part = []( raw_sensor_base & part, const stream_profiles & closing )
        {
            if( closing.empty() )
                return;
            if( closing.size() < part.get_active_streams().size() )
                return part.close_streams( closing );
            if( part.is_streaming() )
                part.stop();
            part.close();
        };
        close_part( *_uvc, uvc );
        close_part( *_pose, pose );
        update_active_streams();
    }


    void uvc_and_pose_sensor::update_active_streams()
    {
        auto active = _pose->get_active_streams();
        auto const uvc = _uvc->get_active_streams();
        active.insert( active.end(), uvc.begin(), uvc.end() );
        set_active_streams( active );
        _is_opened = _pose->is_opened() || _uvc->is_opened();
    }


    void uvc_and_pose_sensor::start( rs2_frame_callback_sptr callback )
    {
        if( _is_streaming )
            throw wrong_api_call_sequence_exception( "start(...) failed: the sensor is already streaming" );
        if( ! _is_opened )
            throw wrong_api_call_sequence_exception( "start(...) failed: the sensor is not open" );
        _callback = callback;
        raise_on_before_streaming_changes( true );
        if( _pose->is_opened() )
            _pose->start( callback );
        try
        {
            if( _uvc->is_opened() )
                _uvc->start( callback );
        }
        catch( ... )
        {
            if( _pose->is_streaming() )
                _pose->stop();
            raise_on_before_streaming_changes( false );
            throw;
        }
        _is_streaming = true;
    }


    void uvc_and_pose_sensor::stop()
    {
        if( ! _is_streaming )
            throw wrong_api_call_sequence_exception( "stop() failed: the sensor is not streaming" );
        _is_streaming = false;
        if( _pose->is_streaming() )
            _pose->stop();
        if( _uvc->is_streaming() )
            _uvc->stop();
        raise_on_before_streaming_changes( false );
        _callback.reset();
    }


    void uvc_and_pose_sensor::register_metadata( rs2_frame_metadata_value metadata,
                                                 std::shared_ptr< md_attribute_parser_base > metadata_parser ) const
    {
        _uvc->register_metadata( metadata, metadata_parser );
    }


    void uvc_and_pose_sensor::register_notifications_callback( rs2_notifications_callback_sptr callback )
    {
        raw_sensor_base::register_notifications_callback( callback );
        _uvc->register_notifications_callback( callback );
    }
}
