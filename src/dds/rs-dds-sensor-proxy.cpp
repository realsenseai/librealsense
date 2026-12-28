// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2024 RealSense, Inc. All Rights Reserved.

#include "rs-dds-sensor-proxy.h"
#include "rs-dds-option.h"

#include <src/software-device.h>

#include <realdds/dds-device.h>
#include <realdds/dds-time.h>
#include <realdds/dds-sample.h>
#include <realdds/dds-exceptions.h>

#include <realdds/topics/device-info-msg.h>
#include <realdds/topics/image-msg.h>
#include <realdds/topics/imu-msg.h>
#include <realdds/topics/string-msg.h>
#include <realdds/topics/dds-topic-names.h>
#include <src/object-detection-frame.h>

#include <src/core/options-registry.h>
#include <src/core/frame-callback.h>
#include <src/core/roi.h>
#include <src/core/time-service.h>
#include <src/stream.h>
#include <src/context.h>
#include <src/image.h>

#include <src/proc/color-formats-converter.h>
#include <src/proc/h264-decoder.h>
#include <src/proc/y16-10msb-to-y16.h>
#include <src/proc/rotation-filter.h>

#include <rsutils/string/nocase.h>
#include <rsutils/deferred.h>
#include <rsutils/json.h>

#include <dds/rs-dds-device-proxy.h>
#include <dds/rs-dds-embedded-decimation-filter.h>
#include <dds/rs-dds-embedded-temporal-filter.h>
#include <dds/rs-dds-embedded-close-range-filter.h>
#include <dds/rs-dds-close-range-control.h>
#include <src/ds/features/icr-filter-feature.h>

#include <src/ds/ds-private.h>

#include "rs-dds-depth-sensor-proxy.h"
#include "rs-dds-perception-sensor-proxy.h"

#include <cmath>
#include <cstring>

using namespace realdds;
using rsutils::json;


namespace librealsense {


// Mirrors realdds::dds_video_stream_profile::is_compressed_encoding()
static bool is_compressed_format( rs2_format format )
{
    return format == RS2_FORMAT_MJPEG || format == RS2_FORMAT_H264;
}


dds_sensor_proxy::dds_sensor_proxy( std::string const & sensor_name,
                                    software_device * owner,
                                    std::shared_ptr< realdds::dds_device > const & dev )
    : software_sensor( sensor_name, owner )
    , _dev( dev )
    , _name( sensor_name )
    , _md_enabled( dev->supports_metadata() )
    , _imu_xz_flipped( dev->device_info().name().find( "D555" ) != std::string::npos )
{
    rsutils::json const & settings = owner->get_context()->get_settings();
    if( auto interval_j = settings.nested( std::string( "options-update-interval", 23 ) ) )
    {
        auto interval = interval_j.get< uint32_t >();  // NOTE: can throw!
        _options_watcher.set_update_interval( std::chrono::milliseconds( interval ) );
    }
}


bool dds_sensor_proxy::extend_to( rs2_extension extension_type, void ** ptr )
{
    if( extension_type == RS2_EXTENSION_ROI )
    {
        // We do not extend roi_sensor_interface, as our support is enabled only if there's an option with the specific
        // type! Instead, we expose through extend_to() only if such an option is found. See add_option().
        if( _roi_support )
        {
            *ptr = _roi_support.get();
            return true;
        }
    }
    return super::extend_to( extension_type, ptr );
}


void dds_sensor_proxy::add_dds_stream( sid_index sidx, std::shared_ptr< realdds::dds_stream > const & stream )
{
    auto & s = _streams[sidx];
    if( s )
    {
        LOG_ERROR( "stream at " << sidx.to_string() << " already exists for sensor '" << get_name() << "'" );
        return;
    }
    s = stream;
}


stream_profiles dds_sensor_proxy::init_stream_profiles()
{
    auto profiles = get_raw_stream_profiles();

    auto format = get_format_conversion();
    if( format_conversion::raw == format )
    {
        // NOTE: this is not meant for actual streaming at this time -- actual behavior of the
        // formats_converter has not been implemented!
    }
    else
    {
        register_converters();
        if( format_conversion::basic == format )
            _formats_converter.drop_non_basic_formats();
        profiles = _formats_converter.get_all_possible_profiles( profiles );
    }

    sort_profiles( profiles );
    return profiles;
}


void dds_sensor_proxy::register_converters()
{
    // Some stream types have typicaly more then one stream, indexes must be used to differentiate them and needs to be
    // set in converter target profiles. Gather info for such stream types in one loop over all profiles.
    std::set< int > y8_indexes;
    std::set< int > y16_indexes;
    std::set< int > m420_indexes;
    std::set< int > jpeg_indexes;
    std::set< int > z16_indexes;
    std::set< int > h264_indexes;
    for( auto & stream : streams() )
    {
        for( auto & profile : stream.second->profiles() )
        {
            if( auto vsp = std::dynamic_pointer_cast< realdds::dds_video_stream_profile >( profile ) )
                if( vsp->encoding().to_rs2() == RS2_FORMAT_Y8 )
                    y8_indexes.insert( stream.first.index );
                else if( vsp->encoding().to_rs2() == RS2_FORMAT_Y16 )
                    y16_indexes.insert( stream.first.index );
                else if( vsp->encoding().to_rs2() == RS2_FORMAT_M420 )
                    m420_indexes.insert( stream.first.index );
                else if( vsp->encoding().to_rs2() == RS2_FORMAT_MJPEG )
                    jpeg_indexes.insert( stream.first.index );
                else if( vsp->encoding().to_rs2() == RS2_FORMAT_Z16 )
                    z16_indexes.insert( stream.first.index );
                else if( vsp->encoding().to_rs2() == RS2_FORMAT_H264 )
                    h264_indexes.insert( stream.first.index );
        }
    }

    // Color
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_RGB8, RS2_STREAM_COLOR ) );
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_RGBA8, RS2_STREAM_COLOR ) );
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_BGR8, RS2_STREAM_COLOR ) );
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_BGRA8, RS2_STREAM_COLOR ) );
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_RAW16, RS2_STREAM_COLOR ) );

    _formats_converter.register_converters(
        processing_block_factory::create_pbf_vector< uyvy_converter >(
            RS2_FORMAT_UYVY,
            { RS2_FORMAT_UYVY, RS2_FORMAT_YUYV, RS2_FORMAT_RGB8, RS2_FORMAT_Y8, RS2_FORMAT_RGBA8, RS2_FORMAT_BGR8, RS2_FORMAT_BGRA8 },
            RS2_STREAM_COLOR ) );
    _formats_converter.register_converters(
        processing_block_factory::create_pbf_vector< yuy2_converter >(
            RS2_FORMAT_YUYV,
            { RS2_FORMAT_YUYV, RS2_FORMAT_RGB8, RS2_FORMAT_Y8, RS2_FORMAT_RGBA8, RS2_FORMAT_BGR8, RS2_FORMAT_BGRA8 },
            RS2_STREAM_COLOR ) );

    if( ! m420_indexes.empty() )
    {
        std::vector< stream_profile > passthrough_profiles;
        for( int index : m420_indexes )
            passthrough_profiles.push_back( { RS2_FORMAT_M420, RS2_STREAM_COLOR, index } );
        _formats_converter.register_converter( { { RS2_FORMAT_M420, RS2_STREAM_COLOR } }, passthrough_profiles,
                                               []() { return std::make_shared< identity_processing_block >(); } );

        for( auto format : { RS2_FORMAT_RGB8, RS2_FORMAT_RGBA8, RS2_FORMAT_BGR8, RS2_FORMAT_BGRA8 } )
        {
            std::vector< stream_profile > targets;
            for( int index : m420_indexes )
                targets.push_back( { format, RS2_STREAM_COLOR, index } );
            _formats_converter.register_converter( { { RS2_FORMAT_M420, RS2_STREAM_COLOR } }, targets,
                                                   [format]() { return std::make_shared< m420_converter >( format ); } );
        }
    }

    // Before JPEG on purpose: the two share a stream and a geometry, and both can produce RGB8, so the one
    // registered first wins the tie. H.264 costs far less bandwidth, so it is the better source where we can
    // decode it; where we cannot, nothing here targets RGB8 and JPEG takes over.
    if( h264_indexes.size() > 0 )
    {
        // Passthrough, so an application can take the access units and decode them itself. Offered
        // on every platform - it needs no decoder.
        for( int index : h264_indexes )
            _formats_converter.register_converter(
                processing_block_factory::create_id_pbf( RS2_FORMAT_H264, RS2_STREAM_COLOR, index ) );

        // Decoding to RGB8 is only offered where the platform has a decoder
        if( h264_decoder::is_supported() )
        {
            std::vector< stream_profile > target_profiles;
            for( int index : h264_indexes )
                target_profiles.push_back( { RS2_FORMAT_RGB8, RS2_STREAM_COLOR, index } );
            _formats_converter.register_converter( { { RS2_FORMAT_H264, RS2_STREAM_COLOR } }, target_profiles,
                                                   []() { return std::make_shared< h264_decoder >( RS2_FORMAT_RGB8 ); } );
        }
    }

    if( jpeg_indexes.size() > 0 )
    {
        std::vector< stream_profile > target_profiles, passthrough_profiles;
        for( int index : jpeg_indexes )
        {
            target_profiles.push_back( { RS2_FORMAT_RGB8, RS2_STREAM_COLOR, index } );
            passthrough_profiles.push_back( { RS2_FORMAT_MJPEG, RS2_STREAM_COLOR, index } );
        }
        _formats_converter.register_converter( { { RS2_FORMAT_MJPEG, RS2_STREAM_COLOR } }, target_profiles,
                                               []() { return std::make_shared< mjpeg_converter >( RS2_FORMAT_RGB8 ); } );
        _formats_converter.register_converter( { { RS2_FORMAT_MJPEG, RS2_STREAM_COLOR } }, passthrough_profiles,
                                               []() { return std::make_shared< identity_processing_block >(); } );
    }

    // Depth. A device can expose more than one, e.g. raw depth next to device-aligned depth, so the
    // target profiles carry an index each and the source needs a type for the converter to respect it.
    if( z16_indexes.size() > 0 )
    {
        std::vector< stream_profile > target_profiles;
        for( int index : z16_indexes )
            target_profiles.push_back( { RS2_FORMAT_Z16, RS2_STREAM_DEPTH, index } );
        _formats_converter.register_converter( { { { RS2_FORMAT_Z16, RS2_STREAM_DEPTH } }, target_profiles,
                                               []() { return std::make_shared< identity_processing_block >(); } } );
    }

    // Infrared (converter source needs type to be handled properly by formats_converter)
    if( y8_indexes.size() > 0 )
    {
        std::vector< stream_profile > target_profiles;
        for( int index : y8_indexes )
            target_profiles.push_back( { RS2_FORMAT_Y8, RS2_STREAM_INFRARED, index } );
        _formats_converter.register_converter( { { { RS2_FORMAT_Y8, RS2_STREAM_INFRARED } }, target_profiles,
                                               []() { return std::make_shared< identity_processing_block >(); } } );
    }

    if( y16_indexes.size() > 0 )
    {
        std::vector< stream_profile > target_profiles;
        for( int index : y16_indexes )
            target_profiles.push_back( { RS2_FORMAT_Y16, RS2_STREAM_INFRARED, index } );
        std::string product_line = get_device().get_info( RS2_CAMERA_INFO_PRODUCT_LINE );
        bool d400 = product_line.find("D400") != std::string::npos;
        _formats_converter.register_converter( { { { RS2_FORMAT_Y16, RS2_STREAM_INFRARED } }, target_profiles,
                                               [d400]() -> std::shared_ptr< stream_filter_processing_block >
                                               {
                                                   // Y16 is calibration format, sent with 10bit data that needs conversion to 16bit.
                                                   // D400 products don't have DDS so we use rs-dds-adapter that already converts.
                                                   // Calibration with other products that use rs-dds-adapter is currently not supported.
                                                   if( d400 )
                                                       return std::make_shared< identity_processing_block >();
                                               
                                                   return std::make_shared< y16_10msb_to_y16 >();
                                               } } );
    }

    // Motion
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_COMBINED_MOTION, RS2_STREAM_MOTION ) );

    // Confidence
    _formats_converter.register_converter( processing_block_factory::create_id_pbf( RS2_FORMAT_RAW8, RS2_STREAM_CONFIDENCE ) );

    // Perception
    _formats_converter.register_converter( { { { RS2_FORMAT_Y8, RS2_STREAM_OBJECT_DETECTION } },
                                             { { RS2_FORMAT_Y8, RS2_STREAM_OBJECT_DETECTION } },
                                            []() { return std::make_shared< identity_processing_block >(); } } );
}


rsutils::subscription dds_sensor_proxy::register_options_changed_callback( options_watcher::callback && cb )
{
    return _options_watcher.subscribe( std::move( cb ) );
}

stream_profiles dds_sensor_proxy::get_active_streams() const 
{
    return _active_converted_profiles;
}

std::shared_ptr< realdds::dds_video_stream_profile >
dds_sensor_proxy::find_profile( sid_index sidx, realdds::dds_video_stream_profile const & profile ) const
{
    auto it = _streams.find( sidx );
    if( it == _streams.end() )
    {
        LOG_ERROR( "Invalid stream index " << sidx.to_string() << " in rs2 profile for sensor '" << get_name() << "'" );
    }
    else
    {
        auto & stream = it->second;
        for( auto & sp : stream->profiles() )
        {
            auto vsp = std::static_pointer_cast< realdds::dds_video_stream_profile >( sp );
            if( profile.width() == vsp->width() && profile.height() == vsp->height()
                && profile.encoding() == vsp->encoding() && profile.frequency() == vsp->frequency() )
            {
                return vsp;
            }
        }
    }
    return std::shared_ptr< realdds::dds_video_stream_profile >();
}


std::shared_ptr< realdds::dds_stream_profile >
dds_sensor_proxy::find_profile( sid_index sidx, realdds::dds_stream_profile const & profile ) const
{
    auto it = _streams.find( sidx );
    if( it == _streams.end() )
    {
        LOG_ERROR( "Invalid stream index " << sidx.to_string() << " in rs2 profile for sensor '" << get_name() << "'" );
    }
    else
    {
        auto & stream = it->second;
        for( auto & sp : stream->profiles() )
        {
            if( profile.frequency() == sp->frequency() )
            {
                return sp;
            }
        }
    }
    return std::shared_ptr< realdds::dds_stream_profile >();
}


realdds::dds_stream_profiles dds_sensor_proxy::find_dds_profiles( const librealsense::stream_profiles & source_profiles ) const
{
    realdds::dds_stream_profiles realdds_profiles;
    for( size_t i = 0; i < source_profiles.size(); ++i )
    {
        auto & sp = source_profiles[i];
        sid_index sidx( sp->get_unique_id(), sp->get_stream_index() );
        if( auto const vsp = As< video_stream_profile >( sp ) )
        {
            auto video_profile = find_profile( sidx, 
                                               realdds::dds_video_stream_profile( sp->get_framerate(),
                                                                                  realdds::dds_video_encoding::from_rs2( sp->get_format() ),
                                                                                  vsp->get_width(),
                                                                                  vsp->get_height() ) );
            if( video_profile )
                realdds_profiles.push_back( video_profile );
            else
                LOG_ERROR( "no profile found in stream for rs2 profile " << vsp );
        }
        else if( Is< motion_stream_profile >( sp ) )
        {
            auto motion_profile = find_profile( sidx, realdds::dds_motion_stream_profile( source_profiles[i]->get_framerate() ) );
            if( motion_profile )
                realdds_profiles.push_back( motion_profile );
            else
                LOG_ERROR( "no profile found in stream for rs2 profile " << sp );
        }
        else if( sp->get_stream_type() == RS2_STREAM_OBJECT_DETECTION )
        {
            auto perception_profile = find_profile( sidx, realdds::dds_perception_stream_profile( source_profiles[i]->get_framerate() ) );
            if( perception_profile )
                realdds_profiles.push_back( perception_profile );
            else
                LOG_ERROR( "no profile found in stream for rs2 profile " << sp );
        }
        else
        {
            LOG_ERROR( "unknown stream profile type for rs2 profile " << sp );
        }
    }

    return realdds_profiles;
}

std::vector< rs2_format > dds_sensor_proxy::get_wire_formats( const stream_profile_interface & profile ) const
{
    if( get_format_conversion() == format_conversion::raw )
        return super::get_wire_formats( profile );
    auto const p = to_profile( &profile );
    for( auto & sp : get_stream_profiles() )
        if( to_profile( sp.get() ) == p )
            return _formats_converter.get_source_formats( sp );
    throw invalid_value_exception( "Not a stream profile of " + get_name() );
}


void dds_sensor_proxy::open_with_wire_formats( const stream_profiles & requests, const std::vector< rs2_format > & wire_formats )
{
    _requested_wire_formats = requested_wire_formats( *this, requests, wire_formats );
    rsutils::deferred clear( [this] { _requested_wire_formats.clear(); } );
    open( requests );
}


void dds_sensor_proxy::open( const stream_profiles & profiles )
{
    _active_converted_profiles = profiles;
    auto source_profiles = profiles; // Start with user requested profiles
    if( get_format_conversion() != format_conversion::raw )
    {
        _formats_converter.prepare_to_convert( profiles, _requested_wire_formats );
        source_profiles = _formats_converter.get_active_source_profiles(); // Override with profiles that should be opened on the device
    }
    // TODO - register processing block options?

    for( size_t i = 0; i < source_profiles.size(); ++i )
        if( auto const vsp = As< video_stream_profile >( source_profiles[i] ) )
            log_bandwidth( vsp );

    try
    {
        software_sensor::open( source_profiles ); // Call before send to device to check SDK conditions (not open/streaming/etc...)
        if( source_profiles.size() > 0 )
        {
            realdds::dds_stream_profiles realdds_profiles = find_dds_profiles( source_profiles );
            _dev->open( realdds_profiles );
        }
    }
    catch( realdds::dds_runtime_error const & e )
    {
        software_sensor::close();
        throw invalid_value_exception( e.what() );
    }
}


void dds_sensor_proxy::log_bandwidth( const std::shared_ptr< video_stream_profile > & vsp ) const
{
    size_t width = vsp->get_width();
    size_t height = vsp->get_height();
    size_t fps = vsp->get_framerate();
    size_t bpp = get_image_bpp( vsp->get_format() );

    auto stream_it = _streams.find( sid_index( vsp->get_unique_id(), vsp->get_stream_index() ) );
    std::string stream_name = "";
    if( stream_it != _streams.end() )
        stream_name = stream_it->second->name();
    else
        LOG_ERROR( "Profile (" << vsp->get_unique_id() << "," << vsp->get_stream_index() << ") not found in streams!" );

    size_t mbps = width * height * bpp * fps / ( 1000 * 1000 ); // Network bandwidth calculation use decimal megabits
    LOG_INFO( rsutils::string::from() << stream_name << " bandwidth usage " << mbps << "Mbps. (width " << width
                                      << " * height " << height << " * bpp " << bpp << " * fps " << fps << ")" );
}


void dds_sensor_proxy::handle_video_data( std::vector< uint8_t > && buffer,
                                          realdds::dds_time && timestamp,
                                          realdds::dds_sample && dds_sample,
                                          const std::shared_ptr< stream_profile_interface > & profile,
                                          streaming_impl & streaming )
{
    frame_additional_data data;  // with NO metadata by default!
    data.system_time = time_service::get_time();  // time of arrival in system clock
    data.backend_timestamp                        // time when the underlying backend (DDS) received it
        = static_cast< rs2_time_t >( realdds::time_to_double( dds_sample.reception_timestamp ) * SECONDS_TO_MILLISEC );
    data.timestamp               // in ms
        = static_cast< rs2_time_t >( realdds::time_to_double( timestamp ) * SECONDS_TO_MILLISEC );
    data.last_timestamp = streaming.last_timestamp.exchange( data.timestamp );
    data.timestamp_domain;  // from metadata, or leave default (hardware domain)
    data.depth_units;       // from metadata
    data.frame_number;      // filled in only once metadata is known
    data.raw_size = static_cast< uint32_t >( buffer.size() );

    auto vid_profile = dynamic_cast< video_stream_profile_interface * >( profile.get() );
    if( ! vid_profile )
        throw invalid_value_exception( "non-video profile provided to on_video_frame" );

    auto format = vid_profile->get_format();
    auto height = vid_profile->get_height();
    auto width = vid_profile->get_width();
    auto stride = static_cast< int >(height > 0 ? data.raw_size / height : data.raw_size );
    // Packed formats such as M420 have 12 bits per pixel. Convert to bytes only after counting all pixels.
    auto const bits_per_pixel = get_image_bpp( format );
    auto const expected_size = size_t( width ) * height * bits_per_pixel / 8;
    if( is_compressed_format( format ) )
    {
        // realdds already drops empty payloads; this guards in case that ever changes
        if( ! data.raw_size )
            throw invalid_value_exception( "Received an empty compressed frame" );
    }
    else if( data.raw_size != expected_size )
        throw invalid_value_exception( rsutils::string::from() << "Received frame with unexpected size " << data.raw_size << ", expected " << expected_size );

    auto new_frame_interface = allocate_new_video_frame( vid_profile, stride, bits_per_pixel, std::move( data ) );
    if( ! new_frame_interface )
        return;

    auto new_frame = static_cast< frame * >( new_frame_interface );
    librealsense::assign_frame_data( new_frame->data, std::move( buffer ) );

    if( _md_enabled )
    {
        streaming.syncer.enqueue_frame( timestamp.to_ns(), streaming.syncer.hold( new_frame ) );
    }
    else
    {
        add_no_metadata( new_frame, streaming );
        invoke_new_frame( new_frame,
                          nullptr,    // pixels are already inside new_frame->data
                          nullptr );  // so no deleter is necessary
    }
}


void dds_sensor_proxy::handle_motion_data( realdds::topics::imu_msg && imu,
                                           realdds::dds_sample && sample,
                                           const std::shared_ptr< stream_profile_interface > & profile,
                                           streaming_impl & streaming )
{
    frame_additional_data data;  // with NO metadata by default!
    data.system_time = time_service::get_time();  // time of arrival in system clock
    data.backend_timestamp                        // time when the underlying backend (DDS) received it
        = static_cast< rs2_time_t >( realdds::time_to_double( sample.reception_timestamp ) * SECONDS_TO_MILLISEC );
    data.timestamp               // in ms
        = static_cast< rs2_time_t >( realdds::time_to_double( imu.timestamp() ) * SECONDS_TO_MILLISEC );
    data.last_timestamp = streaming.last_timestamp.exchange( data.timestamp );
    data.timestamp_domain;  // leave default (hardware domain)
    data.last_frame_number = streaming.last_frame_number.fetch_add( 1 );
    data.frame_number = data.last_frame_number + 1;
    data.raw_size = sizeof( rs2_combined_motion );

    auto new_frame_interface = allocate_new_frame( RS2_EXTENSION_MOTION_FRAME, profile.get(), std::move( data ) );
    if( ! new_frame_interface )
        return;

    auto new_frame = static_cast< frame * >( new_frame_interface );
    new_frame->data.resize( sizeof( rs2_combined_motion ) );
    rs2_combined_motion * m = reinterpret_cast< rs2_combined_motion * >( new_frame->data.data() );
    m->orientation.x = imu.imu_data().orientation().x();
    m->orientation.y = imu.imu_data().orientation().y();
    m->orientation.z = imu.imu_data().orientation().z();
    m->orientation.w = imu.imu_data().orientation().w();
    // Same IMU to depth alignment the USB path applies to D555 (diag(-1,1,-1))
    double const xz_sign = _imu_xz_flipped ? -1. : 1.;
    m->angular_velocity.x = xz_sign * imu.gyro_data().x();  // should be in rad/sec
    m->angular_velocity.y = imu.gyro_data().y();
    m->angular_velocity.z = xz_sign * imu.gyro_data().z();
    m->linear_acceleration.x = xz_sign * imu.accel_data().x();  // should be in m/s^2
    m->linear_acceleration.y = imu.accel_data().y();
    m->linear_acceleration.z = xz_sign * imu.accel_data().z();

    // No metadata for motion streams, therefore no syncer
    invoke_new_frame( new_frame,
                      nullptr,    // pixels are already inside new_frame->data
                      nullptr );  // so no deleter is necessary
}


void dds_sensor_proxy::handle_new_metadata( std::string const & stream_name,
                                            std::shared_ptr< const json > const & dds_md )
{
    if( ! _md_enabled )
        return;

    auto it = _streaming_by_name.find( stream_name );
    if( it != _streaming_by_name.end() )
    {
        if( auto timestamp = dds_md->nested( realdds::topics::metadata::key::header,
                                             realdds::topics::metadata::header::key::timestamp ) )
            it->second.syncer.enqueue_metadata( timestamp.get< realdds::dds_nsec >(), dds_md );
        else
            throw std::runtime_error( "missing metadata header/timestamp" );
    }
    // else we're not streaming -- must be another client that's subscribed
}


void dds_sensor_proxy::handle_perception_data( realdds::topics::string_msg && msg,
                                               realdds::dds_sample && sample,
                                               const std::shared_ptr< stream_profile_interface > & profile,
                                               streaming_impl & streaming )
{
    json j;
    try
    {
        j = json::parse( msg.data() );
    }
    catch( json::exception const & e )
    {
        LOG_ERROR( "Failed to parse perception JSON: " << e.what() );
        return;
    }

    frame_additional_data data;                   // with NO metadata by default!
    data.system_time = time_service::get_time();  // time of arrival in system clock
    data.backend_timestamp                        // time when the underlying backend (DDS) received it
        = static_cast< rs2_time_t >( realdds::time_to_double( sample.reception_timestamp ) * SECONDS_TO_MILLISEC );
    if( auto ts_j = j.nested( "timestamp_us" ) )  // timestamp as provided by the perception engine, convert to millisec
        data.timestamp = ts_j.get< double >() * MICROSEC_TO_MILLISEC;
    data.last_timestamp = streaming.last_timestamp.exchange( data.timestamp );
    data.timestamp_domain;                        // leave default (hardware domain)
    // If frame_id supplied, we try to use it. If not supplied, we use an increasing counter.
    if( j.nested( "frame_id" ).get_ex( data.frame_number ) )
    {
        data.last_frame_number = streaming.last_frame_number.exchange( data.frame_number );
        if( data.frame_number != data.last_frame_number + 1 && data.last_frame_number )
            LOG_DEBUG( get_string( profile->get_stream_type() ) << " frame drop? Expecting " << data.last_frame_number + 1 << ", got " << data.frame_number );
    }
    else
    {
        data.last_frame_number = streaming.last_frame_number.fetch_add( 1 );
        data.frame_number = data.last_frame_number + 1;
    }

    frame_interface * new_frame_interface;
    auto n_detections = j.nested( "number_of_detections" ).default_value< uint16_t >( 0 );
    auto detections_j = j.nested( "detections" );
    if( ! detections_j.is_array() || detections_j.size() != n_detections )
    {
        LOG_ERROR( "Invalid detections array received" );
        return;
    }
    
    size_t const entry_size = sizeof( object_detection_frame::object_detection_payload_entry );
    size_t const base_size = sizeof( object_detection_frame::object_detection_frame_header )
                           + sizeof( object_detection_frame::object_detection_payload_header );
    size_t const detections_size = n_detections * entry_size;
    size_t const total_size = base_size + detections_size;

    data.raw_size = static_cast< uint32_t >( total_size );

    if (n_detections > 0)
    {
        new_frame_interface = allocate_new_frame( RS2_EXTENSION_OBJECT_DETECTION_FRAME, profile.get(), std::move( data ) );
    }
    else
    {
        // Currently only object detection frames are supported in perception streams, but in future, when we have more
        // types of perception frames, we will want to allocate the correct type. For now, we allocate the same
        // object detection frame type.
        new_frame_interface = allocate_new_frame( RS2_EXTENSION_OBJECT_DETECTION_FRAME, profile.get(), std::move( data ) );
        //new_frame_interface = allocate_new_frame( RS2_EXTENSION_PERCEPTION_FRAME, profile.get(), std::move( data ) );
    }
    if( ! new_frame_interface )
    {
        LOG_ERROR( "Failed to allocate new frame" );
        return;
    }

    auto new_frame = static_cast< frame * >( new_frame_interface );
    new_frame->data.resize( total_size );
    auto * header = reinterpret_cast< object_detection_frame::object_detection_frame_header * >(
        new_frame->data.data() );
    auto * payload = reinterpret_cast< object_detection_frame::object_detection_payload_header * >(
        new_frame->data.data() + sizeof( *header ) );
    auto * entries = new_frame->data.data() + base_size;

    // Fill payload fields
    payload->timestamp_ms = new_frame->additional_data.timestamp;
    payload->frame_id = new_frame->additional_data.frame_number;
    payload->number_of_detections = n_detections;
    payload->source = static_cast< uint8_t >( object_detection_frame::source::RGB ); // Currently only RGB is supported.
    j.nested( "source_frame_id" ).get_ex( payload->source_frame_id );

    // Fill detection entries
    for( uint16_t idx = 0; idx < n_detections; ++idx )
    {
        auto const & det = detections_j[idx];
        object_detection_frame::object_detection_payload_entry entry{};
        entry.detection_id = idx;
        det.nested( "class_id" ).get_ex( entry.detection_type );
        det.nested( "confidence" ).get_ex( entry.confidence );
        det.nested( "x1" ).get_ex( entry.top_left_x );
        det.nested( "y1" ).get_ex( entry.top_left_y );
        det.nested( "x2" ).get_ex( entry.bottom_right_x );
        det.nested( "y2" ).get_ex( entry.bottom_right_y );
        det.nested( "distance" ).get_ex( entry.distance );

        auto const world = det.nested( "world_pos" );
        auto const image = det.nested( "image_pos" );
        if( world.is_object() && image.is_object() )
        {
            world.nested( "x" ).get_ex( entry.world_x );
            world.nested( "y" ).get_ex( entry.world_y );
            world.nested( "z" ).get_ex( entry.world_z );
            image.nested( "x" ).get_ex( entry.image_x );
            image.nested( "y" ).get_ex( entry.image_y );
        }
        // else leave world/image at entry{}'s zero-init - world_z == 0 correctly marks this entry COM-invalid downstream.
        memcpy( entries + idx * entry_size, &entry, sizeof( entry ) );
    }

    // Fill header
    header->magic_number = object_detection_frame::MAGIC_NUMBER;
    header->version = object_detection_frame::VERSION_V3;
    header->data_type = static_cast< uint8_t >( perception_frame::type::OBJECT_DETECTION );
    header->flags = 0;
    header->size  = static_cast< uint32_t >( total_size - sizeof( *header ) );
    header->spare = 0;
    uint8_t * payload_data = new_frame->data.data() + sizeof( *header );
    header->crc32 = rsutils::number::calc_crc32( payload_data, header->size );

    // No metadata for perception streams, therefore no syncer
    invoke_new_frame( new_frame,
                      nullptr,    // pixels are already inside new_frame->data
                      nullptr );  // so no deleter is necessary
}


void dds_sensor_proxy::add_no_metadata( frame * const f, streaming_impl & streaming )
{
    // Without MD, we have no way of knowing the frame-number - we assume it's one higher than the last
    f->additional_data.last_frame_number = streaming.last_frame_number.fetch_add( 1 );
    f->additional_data.frame_number = f->additional_data.last_frame_number + 1;

    // the frame should already have empty metadata, so no need to do anything else
}


void dds_sensor_proxy::add_frame_metadata( frame * const f,
                                           json const & dds_md,
                                           streaming_impl & streaming )
{
    auto md_header = dds_md.nested( realdds::topics::metadata::key::header );
    auto md = dds_md.nested( realdds::topics::metadata::key::metadata );

    // A frame number is "optional". If the server supplies it, we try to use it for the simple fact that,
    // otherwise, we have no way of detecting drops without some advanced heuristic tracking the FPS and
    // timestamps. If not supplied, we use an increasing counter.
    // Note that if we have no metadata, we have no frame-numbers! So we need a way of generating them
    if( md_header.nested( realdds::topics::metadata::header::key::frame_number )
            .get_ex( f->additional_data.frame_number ) )
    {
        f->additional_data.last_frame_number = streaming.last_frame_number.exchange( f->additional_data.frame_number );
        if( f->additional_data.frame_number != f->additional_data.last_frame_number + 1
            && f->additional_data.last_frame_number )
        {
            LOG_DEBUG( dds_md.nested( realdds::topics::metadata::key::stream_name ).string_ref_or_empty()
                       << " frame drop? expecting " << f->additional_data.last_frame_number + 1 << "; got "
                       << f->additional_data.frame_number );
        }
    }
    else
    {
        f->additional_data.last_frame_number = streaming.last_frame_number.fetch_add( 1 );
        f->additional_data.frame_number = f->additional_data.last_frame_number + 1;
    }

    // Timestamp is already set in the frame - must be communicated in the metadata, but only for syncing
    // purposes, so we ignore here. The domain is optional, and really only rs-dds-adapter communicates it
    // because the source is librealsense...
    f->additional_data.timestamp;
    md_header.nested( realdds::topics::metadata::header::key::timestamp_domain ).get_ex( f->additional_data.timestamp_domain );

    if( ! md.empty() )
    {
        // Other metadata fields. Metadata fields that are present but unknown by librealsense will be ignored.
        auto & metadata = reinterpret_cast< metadata_array & >( f->additional_data.metadata_blob );
        for( size_t i = 0; i < static_cast< size_t >( RS2_FRAME_METADATA_COUNT ); ++i )
        {
            auto key = static_cast< rs2_frame_metadata_value >( i );
            std::string const & keystr = librealsense::get_string( key );
            try
            {
                if( auto value_j = md.nested( keystr, &json::is_number_integer ) )
                    metadata[key] = { true, value_j.get< rs2_metadata_type >() };
            }
            catch( json::exception const & )
            {
                // The metadata key doesn't exist or the value isn't the right type... we ignore it!
                // (all metadata is not there when we create the frame, so no need to erase)
            }
        }
    }
}


void dds_sensor_proxy::start( rs2_frame_callback_sptr callback )
{
    // Remove leftovers from previous starts.
    _streaming_by_name.clear();

    for( auto & profile : sensor_base::get_active_streams() )
    {
        auto streamit = _streams.find( sid_index( profile->get_unique_id(), profile->get_stream_index() ) );
        if( streamit == _streams.end() )
        {
            LOG_ERROR( "Profile (" << profile->get_unique_id() << "," << profile->get_stream_index() << ") not found in streams!");
            continue;
        }
        auto const & dds_stream = streamit->second;
        // Opening it will start streaming on the server side automatically
        dds_stream->open( "rt/" + _dev->device_info().topic_root() + '_' + dds_stream->name(), _dev->subscriber() );
        auto & streaming = _streaming_by_name[dds_stream->name()];
        streaming.syncer.on_frame_release( frame_releaser );
        streaming.syncer.on_frame_ready(
            [this, &streaming]( syncer_type::frame_holder && fh, std::shared_ptr< const json > const & md )
            {
                if( _is_streaming ) // stop was not called
                {
                    if( ! md )
                        add_no_metadata( static_cast< frame * >( fh.get() ), streaming );
                    else
                        add_frame_metadata( static_cast< frame * >( fh.get() ), *md, streaming );
                    invoke_new_frame( static_cast< frame * >( fh.release() ), nullptr, nullptr );
                }
            } );
        streaming.syncer.start();

        if( auto dds_video_stream = std::dynamic_pointer_cast< realdds::dds_video_stream >( dds_stream ) )
        {
            dds_video_stream->on_data_available(
                [profile, this, &streaming]( std::vector< uint8_t > && data, realdds::dds_time && timestamp, realdds::dds_sample && sample )
                {
                    if( _is_streaming )
                        handle_video_data( std::move( data ), std::move( timestamp ), std::move( sample ), profile, streaming );
                } );
        }
        else if( auto dds_motion_stream = std::dynamic_pointer_cast< realdds::dds_motion_stream >( dds_stream ) )
        {
            dds_motion_stream->on_data_available(
                [profile, this, &streaming]( realdds::topics::imu_msg && imu, realdds::dds_sample && sample )
                {
                    if( _is_streaming )
                        handle_motion_data( std::move( imu ), std::move( sample ), profile, streaming );
                } );
        }
        else if( auto dds_perception_stream = std::dynamic_pointer_cast< realdds::dds_perception_stream >( dds_stream ) )
        {
            dds_perception_stream->on_data_available(
                [profile, this, &streaming]( realdds::topics::string_msg && msg, realdds::dds_sample && sample )
                {
                    if( _is_streaming )
                        handle_perception_data( std::move( msg ), std::move( sample ), profile, streaming );
                } );
        }
        else
            throw std::runtime_error( "Unsupported stream type" );

        dds_stream->start_streaming();
    }

    rs2_frame_callback_sptr process_cb = callback;
    if( get_format_conversion() != format_conversion::raw )
    {
        _formats_converter.set_frames_callback( callback );
        process_cb = make_frame_callback( [&, this]( frame_holder f ) {
            _formats_converter.convert_frame( f );
        } );
    }

    software_sensor::start( process_cb );
}


void dds_sensor_proxy::stop()
{
    for( auto & profile : sensor_base::get_active_streams() )
    {
        auto streamit = _streams.find( sid_index( profile->get_unique_id(), profile->get_stream_index() ) );
        if( streamit == _streams.end() )
        {
            LOG_ERROR( "Profile (" << profile->get_unique_id() << "," << profile->get_stream_index() << ") not found in streams!" );
            continue;
        }
        auto const & dds_stream = streamit->second;

        dds_stream->stop_streaming();
        dds_stream->close();

        // Nullifing the lambda is commented out because we don't want to nullify in middle of user callback (that might
        // be long) instead we use start/stop.
        //_streaming_by_name[dds_stream->name()].syncer.on_frame_ready( nullptr );
        _streaming_by_name[dds_stream->name()].syncer.stop();

        if( auto dds_video_stream = std::dynamic_pointer_cast< realdds::dds_video_stream >( dds_stream ) )
        {
            dds_video_stream->on_data_available( nullptr );
        }
        else if( auto dds_motion_stream = std::dynamic_pointer_cast< realdds::dds_motion_stream >( dds_stream ) )
        {
            dds_motion_stream->on_data_available( nullptr );
        }
        else if( auto dds_perception_stream = std::dynamic_pointer_cast< realdds::dds_perception_stream >( dds_stream ) )
        {
            dds_perception_stream->on_data_available( nullptr );
        }
        else
            throw std::runtime_error( "Unsupported stream type" );
    }

    // Resets frame source. Nullify streams on_data_available before calling stop.
    software_sensor::stop();

    // Must be done after dds_stream->stop_streaming or we will need to add validity checks to on_data_available,
    // and after software_sensor::stop cause to make sure _is_streaming is false
    // Removed here, same reason of killing on_frame_ready lambda instance. Moved to start()
    //_streaming_by_name.clear();
}


void dds_sensor_proxy::close()
{
    auto source_profiles = _active_converted_profiles;
    if( get_format_conversion() != format_conversion::raw )
    {
        source_profiles = _formats_converter.get_active_source_profiles();
    }
    realdds::dds_stream_profiles realdds_profiles = find_dds_profiles( source_profiles );

    try
    {
        software_sensor::close();
        _dev->close( realdds_profiles );
        _active_converted_profiles.clear();
    }
    catch( realdds::dds_runtime_error const & e )
    {
        throw invalid_value_exception( e.what() );
    }
}


class dds_option_roi_method : public region_of_interest_method
{
    std::shared_ptr< rs_dds_option > _rs_option;

public:
    dds_option_roi_method( std::shared_ptr< rs_dds_option > const & rs_option )
        : _rs_option( rs_option )
    {
    }

    void set( const region_of_interest & roi ) override
    {
        _rs_option->set_value( json::array( { roi.min_x, roi.min_y, roi.max_x, roi.max_y } ) );
    }

    region_of_interest get() const override
    {
        auto j = _rs_option->get_value();
        if( ! j.is_array() )
            throw std::runtime_error( "no ROI available" );
        region_of_interest roi{ j[0], j[1], j[2], j[3] };
        return roi;
    }
};


namespace {

// WORKAROUND: Remove once the firmware ships the new names.
// The firmware still publishes these under their former names; this gives the name it is expected to publish.
std::string const & current_option_name( std::string const & device_name )
{
    static std::map< std::string, std::string > const renamed = {
        { "Align Depth", "Enable Aligned Depth" },
        { "Object Distance", "ObjectDetection_Distance" },
    };

    auto it = renamed.find( device_name );
    return it != renamed.end() ? it->second : device_name;
}

// Options are matched to rs2_option by name. The firmware names a stream's control <Stream>_<Control>
// (ObjectDetection_Distance), which is the SDK's "<Stream> <Control>" (Object Detection Distance).
// Only the match is translated - the option keeps the device's name, which is what set/query-option carry.
// Such an option is owned by its stream, set in owner; it is left untouched otherwise.
std::string sdk_option_name( realdds::dds_option const & option, rs2_stream & owner )
{
    auto const & name = current_option_name( option.get_name() );
    if( auto stream = option.stream() )
    {
        auto prefix = stream->name();
        prefix.erase( std::remove( prefix.begin(), prefix.end(), ' ' ), prefix.end() );
        prefix += '_';
        if( name.compare( 0, prefix.size(), prefix ) == 0 )
        {
            owner = to_rs2_stream_type( stream->type_string() );
            return std::string( rs2_stream_to_string( owner ) ) + ' ' + name.substr( prefix.size() );
        }
    }
    return name;
}

}  // namespace


void dds_sensor_proxy::add_option( std::shared_ptr< realdds::dds_option > option )
{
    bool const ok_if_there = true;
    rs2_stream owner = RS2_STREAM_ANY;
    auto option_id = options_registry::register_option_by_name( sdk_option_name( *option, owner ), ok_if_there );

    if( ! is_valid( option_id ) )
    {
        LOG_ERROR( "Option '" << option->get_name() << "' not found" );
        throw librealsense::invalid_value_exception( "Option '" + option->get_name() + "' not found" );
    }

    if( get_option_handler( option_id ) )
    {
        // Option might already be registered by another stream of this sensor, in that case, we just ignore it.
        LOG_DEBUG( "option '" + option->get_name() + "' already exists in sensor '" + get_name() + "'" );
        return;
    }

    //LOG_DEBUG( "... option -> " << option->get_name() );
    auto opt = std::make_shared< rs_dds_option >(
        option,
        [=]( json value )
        {
            // Send the new value to the remote device; the local value gets cached automatically as part of the reply
            _dev->set_option_value( option, std::move( value ) );
        },
        [=]() -> json
        {
            // We don't have to constantly query the option: we expect to get new values automatically, so can return
            // the "last-known" value:
            return option->get_value();
            // If the value is null, we shouldn't get here (is_enabled() should return false) from the user but it's
            // still possible from internal mechanisms (like the options-watcher).
            // If we query for the actual current value:
            //    return _dev->query_option_value( option );
            // Then we may have get a null even when is_enabled() returned true!
        } );

    // Aligned depth adds and removes a topic, which the device will not do mid-stream
    if( RS2_OPTION_ENABLE_ALIGNED_DEPTH == option_id )
        opt->set_locked_predicate( [this]() { return is_streaming(); } );

    register_option( option_id, opt );
    _options_watcher.register_option( option_id, opt );
    if( owner != RS2_STREAM_ANY )
        _option_owners[option_id] = owner;

    if( std::dynamic_pointer_cast< realdds::dds_rect_option >( option ) && option->get_name() == "Region of Interest" )
    {
        if( _roi_support )
            throw std::runtime_error( "more than one ROI option in stream" );

        auto roi = std::make_shared< roi_sensor_base >();
        roi->set_roi_method( std::make_shared< dds_option_roi_method >( opt ) );
        _roi_support = roi;
    }
}


rs2_stream dds_sensor_proxy::get_option_stream( rs2_option option ) const
{
    auto it = _option_owners.find( option );
    return it == _option_owners.end() ? RS2_STREAM_ANY : it->second;
}


void dds_sensor_proxy::add_local_options()
{
    // It was decided not to handle global timestamp locally. Network and setup variance does not enable accurate estimation.
    // The proper way to sync cameras will be using either the existing External Sync mode or the envisioned "GenLock mode".
    // If device has global time option (e.g. rs-dds-adapter), we can keep it (actual handling is by the remote device).
}


static bool processing_block_exists( processing_blocks const & blocks, std::string const & block_name )
{
    for( auto & block : blocks )
        if( block_name.compare( block->get_info( RS2_CAMERA_INFO_NAME ) ) == 0 )
            return true;

    return false;
}


void dds_sensor_proxy::add_processing_block( std::string const & filter_name )
{
    if( processing_block_exists( get_recommended_processing_blocks(), filter_name ) )
        return;  // Already created by another stream of this sensor

    try
    {
        auto ppb = get_device().get_context()->create_pp_block( filter_name, {} );
        if( ! ppb )
            LOG_WARNING( "Unsupported processing block '" + filter_name + "' received" );
        else
        {
            // Currently processing block factory does not support block settings, add here if needed.
            add_processing_block_settings( filter_name, ppb );
            super::add_processing_block( ppb );
        }
    }
    catch( std::exception const & e )
    {
        // Bad settings, error in configuration, etc.
        LOG_ERROR( "Failed to create processing block '" << filter_name << "': " << e.what() );
    }
}


void dds_sensor_proxy::add_processing_block_settings( const std::string & filter_name,
                                                      std::shared_ptr< librealsense::processing_block_interface > & ppb ) const
{
    if( rsutils::string::nocase_equal( filter_name, "Decimation Filter" ) )
        if( !ppb->supports_option( RS2_OPTION_STREAM_FILTER ) )
            LOG_ERROR( "Decimation Filter does not support stream filter option" );
        else
            if( rsutils::string::nocase_equal( get_name(), "RGB Camera" ) )
            {
                ppb->get_option( RS2_OPTION_STREAM_FILTER ).set( RS2_STREAM_COLOR );
                ppb->get_option( RS2_OPTION_STREAM_FORMAT_FILTER ).set( RS2_FORMAT_ANY );
            }
            else
            {
                ppb->get_option( RS2_OPTION_STREAM_FILTER ).set( RS2_STREAM_DEPTH );
                ppb->get_option( RS2_OPTION_STREAM_FORMAT_FILTER ).set( RS2_FORMAT_Z16 );
            }

    if (rsutils::string::nocase_equal(filter_name, "Rotation Filter"))
    {
        auto rotation = std::dynamic_pointer_cast<librealsense::rotation_filter>(ppb);
        if (!rotation)
            throw std::runtime_error("Failed to cast to rotation filter");
        if (rsutils::string::nocase_equal(get_name(), "RGB Camera"))
        {
            rotation->set_streams_to_rotate({ RS2_STREAM_COLOR });
        }
        else
        {
            rotation->set_streams_to_rotate({ RS2_STREAM_DEPTH, RS2_STREAM_INFRARED });
        }
    }
}


void dds_sensor_proxy::set_frames_callback( rs2_frame_callback_sptr callback )
{
    // This callback is mutable, might be modified.
    // For instance, record_sensor modifies this callback in order to hook it to record frames.

    if( get_format_conversion() != format_conversion::raw )
        _formats_converter.set_frames_callback( callback );
    else
        software_sensor::set_frames_callback( callback );
}


rs2_frame_callback_sptr dds_sensor_proxy::get_frames_callback() const
{
    if( get_format_conversion() != format_conversion::raw )
        return _formats_converter.get_frames_callback();
    else
        return software_sensor::get_frames_callback();
}


void dds_sensor_proxy::add_embedded_filter( std::shared_ptr< realdds::dds_embedded_filter > embedded_filter )
{
    if( ! _embedded_filter_names.insert( embedded_filter->get_name() ).second )
    {
        // Filter might already be added by another stream of this sensor, in that case, we just ignore it.
        LOG_DEBUG( "embedded filter '" << embedded_filter->get_name() << "' already exists in sensor '" << get_name() << "'" );
        return;
    }

    std::shared_ptr< embedded_filter_interface > rs_embedded_filter = nullptr;
    if (auto decimation_filter = std::dynamic_pointer_cast< dds_decimation_filter >(embedded_filter) )
    {
        auto filter = std::make_shared< rs_dds_embedded_decimation_filter >(
            embedded_filter,
            [=](json options_value)
            {
                // Send the new value to the remote device; the local value gets cached automatically as part of the reply
                _dev->set_embedded_filter(embedded_filter, std::move(options_value));
            },
            [=]() -> json
            {
                return _dev->query_embedded_filter(embedded_filter);
            });
        rs_embedded_filter = filter;
    }
    else if (auto temporal_filter = std::dynamic_pointer_cast< dds_temporal_filter >(embedded_filter))
    {
        auto filter = std::make_shared< rs_dds_embedded_temporal_filter >(
            embedded_filter,
            [=](json options_value)
            {
                // Send the new value to the remote device; the local value gets cached automatically as part of the reply
                _dev->set_embedded_filter(embedded_filter, std::move(options_value));
            },
            [=]() -> json
            {
                return _dev->query_embedded_filter(embedded_filter);
            });
        rs_embedded_filter = filter;
    }
    // Older FW publishes Enable/Downscale/Disparity Shift/Threshold only, exposed as scalar options
    else if( std::dynamic_pointer_cast< dds_close_range_filter >( embedded_filter )
             && ! find_dds_option_by_name( embedded_filter->get_options(), "Mode" ) )
    {
        rs_embedded_filter = std::make_shared< rs_dds_embedded_close_range_filter >(
            embedded_filter,
            [=](json options_value)
            {
                // Send the new value to the remote device; the local value gets cached automatically as part of the reply
                _dev->set_embedded_filter(embedded_filter, std::move(options_value));
            },
            [=]() -> json
            {
                return _dev->query_embedded_filter(embedded_filter);
            });
    }
    else if (auto close_range_filter = std::dynamic_pointer_cast< dds_close_range_filter >(embedded_filter))
    {
        // All parameters as rs2_icr_control. Same feature as USB, only the transport of the payload differs
        auto feature = std::make_shared< icr_filter_feature >(
            *_owner,
            *this,
            std::make_shared< rs_dds_close_range_control >( embedded_filter,
                                                            [=]( json options_value )
                                                            {
                                                                // The local values get cached as part of the reply
                                                                _dev->set_embedded_filter( embedded_filter, std::move( options_value ) );
                                                            } ) );
        _owner->register_feature( feature );
        rs_embedded_filter = feature->get_filter();
    }
    else
    {
        throw librealsense::invalid_value_exception("Filter '" + embedded_filter->get_name() + "' not supported");
    }

    if (auto depth_sensor_proxy = dynamic_cast<dds_depth_sensor_proxy*>(this))
    {
        depth_sensor_proxy->add_embedded_filter(rs_embedded_filter);
    }
    else
    {
        throw std::runtime_error("Embedded Filters are only enabled for depth sensor for now");
    }
}


}  // namespace librealsense
