// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "d500-perception.h"

#include "ds/ds-private.h"
#include "d500-info.h"
#include "ds/ds-timestamp.h"
#include <src/global_timestamp_reader.h>
#include <src/backend.h>
#include <src/metadata-parser.h>
#include <src/proc/processing-blocks-factory.h>
#include "stream.h"
#include "platform/platform-utils.h"
#include <src/platform/uvc-option.h>

#include <rsutils/type/fourcc.h>
using rs_fourcc = rsutils::type::fourcc;

#include <map>
#include <vector>

namespace librealsense
{
    // The stream as the GMSL IR node multiplexes it: MUX stream id, metadata id (routing, and its own optional
    // block of 83+ bytes) and the ODET blob padded to 2347 bytes; 3 KB, so reserved on every capture
    const platform::muxed_stream od_muxed_stream
        = { "Object Detection",
            6,
            { uint32_t( md_type::META_DATA_INTEL_OBJECT_DETECTION_ID ), uint32_t( md_type::META_DATA_INTEL_OBJECT_DETECTION_ID ), 83, false },
            { 2347, 1, rs_fourcc( 'G', 'R', 'E', 'Y' ), 2347, true } };

    d500_perception::d500_perception( std::shared_ptr< const d500_info > const & dev_info )
        : device( dev_info )
        , d500_device( dev_info )
        , d500_depth_mapping( dev_info )
        , d500_pose( dev_info )
        , _object_detection_stream( new stream( RS2_STREAM_OBJECT_DETECTION ) )
    {
        std::string physical_port;
        auto od_dev = find_od_device( dev_info, physical_port );
        // A muxed stream has no controls of its own; its XU is the depth node's
        std::shared_ptr< uvc_sensor > xu_host = _is_mipi_device ? get_raw_depth_sensor() : nullptr;

        // One device per interface or MUX stream, so each opens and streams on its own; XUs go to their interface
        std::vector< std::shared_ptr< platform::uvc_device > > devs;
        std::map< uint8_t, size_t > xu_owners;
        if( od_dev )
        {
            if( ! xu_host )
                xu_owners[ds::inference_xu.unit] = devs.size();
            devs.push_back( od_dev );
        }
        if( ! _mapping_devs.empty() )
        {
            xu_owners[ds::mapping_xu.unit] = devs.size();
            devs.insert( devs.end(), _mapping_devs.begin(), _mapping_devs.end() );
            if( ! od_dev )
                physical_port = _mapping_port;
        }
        // The Perception sensor serves the pose; the pose sensor is added to the device only when there is none
        auto const & pose = get_pose_sensor();
        if( devs.empty() )
        {
            if( pose )
                add_sensor( pose );
            return;
        }
        auto pins = std::make_shared< platform::multi_pins_uvc_device >( devs, xu_owners );

        auto od_ep = create_object_detection_device( dev_info->get_context(), pins, physical_port, od_dev != nullptr, xu_host );
        if( pose )
            std::dynamic_pointer_cast< d500_perception_sensor >( od_ep )->attach_pose( pose );
        _object_detection_device_idx = add_sensor( od_ep );
        if( ! _mapping_devs.empty() )
            _depth_mapping_idx = _object_detection_device_idx;
    }

    std::shared_ptr< platform::uvc_device > d500_perception::find_od_device( std::shared_ptr< const d500_info > const & dev_info,
                                                                             std::string & physical_port )
    {
        // Over GMSL the stream is multiplexed on the depth sensor's IR node, and the camera takes it by rate alone;
        // over USB it has its own interface. Sensors outlive the device's HW monitor, so a close at teardown skips
        // the camera command: the camera drops the request itself once the capture closes.
        auto od_dev = get_raw_depth_sensor()->get_uvc_device()->create_muxed_stream_device(
            od_muxed_stream,
            [this, alive = _is_alive]( uint32_t stream_id, bool on, const platform::stream_profile & p )
            {
                if( *alive )
                    enable_muxed_stream( stream_id, on, 0, 0, p.fps );
            } );
        if( od_dev )
        {
            physical_port = od_dev->get_device_location();
            LOG_DEBUG( "Object Detection is multiplexed on " << physical_port );
        }
        else
        {
            // OD VideoControl is MI 9 on all currently supported layouts (D555/D555e,
            // D585 0x0C08 and legacy 0x0B6A) - confirmed with the HKR firmware team.
            constexpr uint32_t od_control_mi = 9;
            auto od_devs_info = filter_by_mi( dev_info->get_group().uvc_devices, od_control_mi );

            // Skip if the device does not expose the stream; the rest of the device enumerates normally.
            if( od_devs_info.empty() )
            {
                LOG_WARNING( "Object detection interface not present - Object Detection not offered" );
                return nullptr;
            }
            if( od_devs_info.size() != 1 )
            {
                LOG_WARNING( "Expected a single object detection interface, found " << od_devs_info.size()
                                                                                    << " - Object Detection not offered" );
                return nullptr;
            }
            od_dev = get_backend()->create_uvc_device( od_devs_info.front() );
            physical_port = od_devs_info.front().device_path;
        }
        return od_dev;
    }

    std::shared_ptr< synthetic_sensor >
    d500_perception::create_object_detection_device( std::shared_ptr< context > ctx,
                                                     std::shared_ptr< platform::multi_pins_uvc_device > od_device,
                                                     const std::string & physical_port,
                                                     bool with_object_detection,
                                                     std::shared_ptr< uvc_sensor > xu_host )
    {
        auto enable_global_time_option = std::shared_ptr< global_time_option >( new global_time_option() );

        std::unique_ptr< frame_timestamp_reader > ts_reader_backup( new ds_timestamp_reader() );
        // Mapping frames carry their capture time in their metadata; Object Detection frames fall back to the backup
        std::unique_ptr< frame_timestamp_reader > ts_reader_metadata( new ds_timestamp_reader_from_metadata_depth_mapping( std::move( ts_reader_backup ) ) );

        // TODO - check the whole timestamp reader chain - do we get the timestamp from UVC header into the metadata? do
        // we need to convert it from ds timestamp to global timestamp? etc
        auto raw_od_ep = std::make_shared< uvc_sensor >(
            "Raw Perception Device",
            od_device,
            std::unique_ptr< frame_timestamp_reader >( new global_timestamp_reader( std::move( ts_reader_metadata ),
                                                                                    _tf_keeper,
                                                                                    enable_global_time_option ) ),
            this );

        auto od_ep = std::make_shared< d500_perception_sensor >( this, raw_od_ep, _object_detection_stream );

        if( ! xu_host )
            xu_host = raw_od_ep;
        if( with_object_detection )
            xu_host->register_xu( ds::inference_xu ); // ensure the XU is initialized every time we power the camera

        od_ep->register_option( RS2_OPTION_GLOBAL_TIME_ENABLED, enable_global_time_option );

        if( with_object_detection && _fw_version >= firmware_version( "7.58.40802.12738" ) )
        {
            auto detection_distance = std::make_shared< uvc_xu_option< uint8_t > >(xu_host,
                                                                                   ds::inference_xu,
                                                                                   ds::d500_xu_id::DETECTION_DISTANCE,
                                                                                   "Enable firmware distance calculation for detections" );
            od_ep->register_option( RS2_OPTION_DETECTION_DISTANCE, detection_distance );
        }

        od_ep->register_info( RS2_CAMERA_INFO_PHYSICAL_PORT, physical_port );

        if( _mapping_devs.empty() )  // else register_metadata() below registers it
            raw_od_ep->register_metadata( RS2_FRAME_METADATA_FRAME_TIMESTAMP,
                                          make_uvc_header_parser( &platform::uvc_header::timestamp ) );
        processing_block_factory od_pbf = { { { RS2_FORMAT_Y8, RS2_STREAM_OBJECT_DETECTION } },
                                            { { RS2_FORMAT_Y8, RS2_STREAM_OBJECT_DETECTION } },
                                            []() { return std::make_shared< identity_processing_block >(); } };
        od_ep->register_processing_block( od_pbf );

        // Object Detection and Occupancy are both GREY; Object Detection is the first sub-device's
        raw_od_ep->set_stream_id_resolver( [with_object_detection, pins = od_device.get()](
            const std::vector< platform::stream_profile > &, const platform::stream_profile & p, rs2_stream & type, std::vector< int > & )
        {
            auto pin = p.pin_index;
            // FW with a custom network also lists its output on this pin as GREY 1024 x H, a width the SDK chose;
            // leave it untyped so it isn't offered as Object Detection
            if( with_object_detection && pins->decode_pin( pin ) == 0 )
                type = p.width == 1024 ? RS2_STREAM_ANY : RS2_STREAM_OBJECT_DETECTION;
            else if( is_pcl_transport( p ) )
                type = RS2_STREAM_POINT_CLOUD;
        } );
        if( ! _mapping_devs.empty() )
        {
            raw_od_ep->enable_incremental_streams();
            register_extrinsics();
            register_options( od_ep, raw_od_ep );
            register_metadata( raw_od_ep );
            register_processing_blocks( od_ep );
            _depth_mapping_active = true;
        }

        return od_ep;
    }

    d500_perception_sensor::d500_perception_sensor( d500_perception * owner,
                                                    std::shared_ptr< uvc_sensor > uvc_sensor,
                                                    std::shared_ptr< stream_interface > object_detection_stream )
        : d500_depth_mapping_sensor( owner, uvc_sensor, mapping_fourcc_to_rs2_format, mapping_fourcc_to_rs2_stream,
                                     perception_sensor::SENSOR_NAME )
        , _object_detection_stream( object_detection_stream )
    {
    }

    void d500_perception_sensor::attach_pose( std::shared_ptr< d500_pose_sensor > pose )
    {
        _pose = std::move( pose );
        _pose->set_source_owner( this );
    }

    static bool is_pose_profile( const std::shared_ptr< stream_profile_interface > & p )
    {
        return p->get_stream_type() == RS2_STREAM_POSE;
    }

    // The pose profile is the pose reader's; the others go to the Perception sensor itself
    static void split_pose( const stream_profiles & all, stream_profiles & pose, stream_profiles & other )
    {
        for( auto const & p : all )
            ( is_pose_profile( p ) ? pose : other ).push_back( p );
    }

    static stream_profiles without_pose( stream_profiles profiles )
    {
        profiles.erase( std::remove_if( profiles.begin(), profiles.end(), is_pose_profile ), profiles.end() );
        return profiles;
    }

    void d500_perception_sensor::open( const stream_profiles & requests )
    {
        stream_profiles pose_requests, other;
        split_pose( requests, pose_requests, other );
        if( ! pose_requests.empty() && ! _pose )
            throw invalid_value_exception( "This device has no pose stream" );

        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        // The pose opens first: the firmware refuses the other opens made before its tracker mode
        if( ! pose_requests.empty() )
        {
            _pose->open( pose_requests );
            if( _started )
            {
                try
                {
                    _pose->start( _callback );
                }
                catch( ... )
                {
                    _pose->close();
                    throw;
                }
            }
        }
        if( other.empty() )
            return;
        if( _pose && _pose->is_opened() )
            for( auto const & p : other )
                if( is_derived_stream( p->get_stream_type() ) )
                    LOG_WARNING( "The first " << get_string( p->get_stream_type() )
                                              << " open in a pose session restarts the tracker from the origin" );
        try
        {
            open_perception_streams( other );
            // Streams added to a started sensor deliver at once; the first one opened after a pose-only start has to start
            if( _started && ! synthetic_sensor::is_streaming() )
                synthetic_sensor::start( _callback );
        }
        catch( ... )
        {
            if( ! pose_requests.empty() )
            {
                if( _pose->is_streaming() )
                    _pose->stop();
                _pose->close();
            }
            throw;
        }
    }

    void d500_perception_sensor::open_perception_streams( const stream_profiles & requests )
    {
        auto & depth_sensor = _owner->get_depth_sensor();
        if( find_stream( requests, RS2_STREAM_OBJECT_DETECTION )
            && depth_sensor.supports_option( RS2_OPTION_DUAL_RGB_RECTIFICATION )
            && depth_sensor.get_option( RS2_OPTION_DUAL_RGB_RECTIFICATION ).query() != 0.f )
            throw wrong_api_call_sequence_exception( "Object detection is not supported while dual RGB rectification is on" );

        // The checks, the selection and the commit inside open() are one transaction, also when a Mapping stream joins live
        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        auto const is_mapping = []( const std::shared_ptr< stream_profile_interface > & p )
        { return p->get_stream_type() != RS2_STREAM_OBJECT_DETECTION && p->get_stream_type() != RS2_STREAM_POSE; };
        auto const active = get_active_streams();
        if( std::count_if( requests.begin(), requests.end(), is_mapping ) + std::count_if( active.begin(), active.end(), is_mapping ) > 1 )
            throw invalid_value_exception( "The Perception sensor streams one of Point Cloud, Labeled Point Cloud, or Occupancy at a time" );
        _owner->colors_with_mapping_or_throw( depth_sensor.get_active_streams(), requests );
        auto const mapping = std::find_if( requests.begin(), requests.end(), is_mapping );
        if( mapping != requests.end() )
            _owner->select_mapping_stream( { *mapping } );
        synthetic_sensor::open( requests );
    }

    void d500_perception_sensor::close()
    {
        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        bool const pose_open = _pose && _pose->is_opened();
        if( pose_open )
        {
            if( _pose->is_streaming() )
                _pose->stop();
            _pose->close();
        }
        if( synthetic_sensor::is_opened() || ! pose_open )  // with nothing open, the base reports it
            synthetic_sensor::close();
        _started = false;
        _callback.reset();
    }

    void d500_perception_sensor::close_streams( const stream_profiles & profiles )
    {
        stream_profiles pose_closing, other;
        split_pose( profiles, pose_closing, other );

        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        if( ! pose_closing.empty() && ! ( _pose && _pose->is_opened() ) )
            throw invalid_value_exception( rsutils::string::from() << pose_closing.front() << " is not open" );
        if( ! other.empty() )
        {
            // Counted without the pose, which the base sensor does not know of: it closes itself with its last stream
            auto remaining = without_pose( d500_depth_mapping_sensor::get_active_streams() );
            for( auto const & closing : other )
                remaining.erase( std::remove_if( remaining.begin(),
                                                 remaining.end(),
                                                 [&]( const std::shared_ptr< stream_profile_interface > & p )
                                                 { return to_profile( p.get() ) == to_profile( closing.get() ); } ),
                                 remaining.end() );
            if( remaining.empty() )
            {
                if( synthetic_sensor::is_streaming() )
                    synthetic_sensor::stop();
                synthetic_sensor::close();
            }
            else
                synthetic_sensor::close_streams( other );
        }
        if( ! pose_closing.empty() )
        {
            if( _pose->is_streaming() )
                _pose->stop();
            _pose->close();
        }
        if( ! synthetic_sensor::is_opened() && ! ( _pose && _pose->is_opened() ) )
        {
            _started = false;
            _callback.reset();
        }
    }

    void d500_perception_sensor::start( rs2_frame_callback_sptr callback )
    {
        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        bool const pose_open = _pose && _pose->is_opened();
        bool const base_open = synthetic_sensor::is_opened();
        if( ! pose_open && ! base_open )
            throw wrong_api_call_sequence_exception( "start(...) failed: the sensor is not open" );
        if( _started )
            throw wrong_api_call_sequence_exception( "start(...) failed: the sensor is already streaming" );
        if( pose_open )
            _pose->start( callback );
        if( base_open )
        {
            try
            {
                // The pose start may have let a recorder wrap the callback; the base start sets it again, so pass that on
                synthetic_sensor::start( pose_open ? get_frames_callback() : callback );
            }
            catch( ... )
            {
                if( pose_open )
                    _pose->stop();
                throw;
            }
        }
        _callback = get_frames_callback();   // streams added live get the recorder's wrapper too
        _started = true;
    }

    // The pose reader has its own source: streaming state and the frames callback (recording wraps it) must cover it too
    bool d500_perception_sensor::is_streaming() const
    {
        return ( _pose && _pose->is_streaming() ) || synthetic_sensor::is_streaming();
    }

    rs2_frame_callback_sptr d500_perception_sensor::get_frames_callback() const
    {
        return _pose && _pose->is_opened() ? _pose->get_frames_callback() : synthetic_sensor::get_frames_callback();
    }

    void d500_perception_sensor::set_frames_callback( rs2_frame_callback_sptr callback )
    {
        bool const pose_open = _pose && _pose->is_opened();   // is_streaming() turns true only after the before-start event
        if( pose_open )
            _pose->set_frames_callback( callback );
        if( ! pose_open || synthetic_sensor::is_opened() )
            synthetic_sensor::set_frames_callback( callback );
        if( _started )
            _callback = std::move( callback );
    }

    int d500_perception_sensor::register_before_streaming_changes_callback( std::function< void( bool ) > callback )
    {
        int const token = synthetic_sensor::register_before_streaming_changes_callback( callback );
        if( _pose )  // the pose reader raises its own changes; one while the base streams too is not a change of this sensor
            _pose_slots[token] = _pose->register_before_streaming_changes_callback(
                [this, callback]( bool streaming ) { if( ! synthetic_sensor::is_streaming() ) callback( streaming ); } );
        return token;
    }

    void d500_perception_sensor::unregister_before_start_callback( int token )
    {
        synthetic_sensor::unregister_before_start_callback( token );
        auto const it = _pose_slots.find( token );
        if( it != _pose_slots.end() )
        {
            _pose->unregister_before_start_callback( it->second );
            _pose_slots.erase( it );
        }
    }

    void d500_perception_sensor::stop()
    {
        std::lock_guard< std::recursive_mutex > lock( _synthetic_configure_lock );
        bool const pose_streaming = _pose && _pose->is_streaming();
        bool const base_streaming = synthetic_sensor::is_streaming();
        if( ! pose_streaming && ! base_streaming )
            throw wrong_api_call_sequence_exception( "stop() failed: the sensor is not streaming" );
        if( pose_streaming )
            _pose->stop();
        if( base_streaming )
            synthetic_sensor::stop();
        _started = false;
    }

    stream_profiles d500_perception_sensor::get_active_streams() const
    {
        // The base sensor may hold the pose profile after a live add; the pose reader is the source of truth for it
        auto active = without_pose( d500_depth_mapping_sensor::get_active_streams() );
        if( _pose )
        {
            auto pose = _pose->get_active_streams();
            active.insert( active.end(), pose.begin(), pose.end() );
        }
        return active;
    }

    std::string d500_perception_sensor::get_depth_mapping_params() const
    {
        return _owner->get_depth_mapping_params();
    }

    void d500_perception_sensor::set_depth_mapping_params( const std::string & params_json_str ) const
    {
        _owner->set_depth_mapping_params( params_json_str );
    }

    stream_profiles d500_perception_sensor::init_stream_profiles()
    {
        // No extrinsics registered for this stream: FW reports detections as color-frame pixels,
        // so it has no pose of its own and nothing transforms through it.
        auto results = d500_depth_mapping_sensor::init_stream_profiles();
        if( _pose )
        {
            auto pose = _pose->get_stream_profiles( profile_tag::PROFILE_TAG_ANY );
            for( auto const & p : pose )
                p->set_name( perception_sensor::POSE_STREAM_NAME );
            results.insert( results.end(), pose.begin(), pose.end() );
        }
        for( auto p : results )
        {
            if( p->get_stream_type() == RS2_STREAM_OBJECT_DETECTION )
            {
                assign_stream( _object_detection_stream, p );
                p->set_name( perception_sensor::STREAM_NAME );
            }
        }
        return results;
    }
}
