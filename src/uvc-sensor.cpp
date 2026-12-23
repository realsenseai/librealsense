// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023-4 RealSense, Inc. All Rights Reserved.

#include "uvc-sensor.h"
#include "device.h"
#include "stream.h"
#include "image.h"
#include "global_timestamp_reader.h"
#include "core/video-frame.h"
#include "core/notification.h"
#include "platform/uvc-option.h"
#include "platform/stream-profile-impl.h"
#include <src/platform/hid-data.h>
#include <src/metadata-parser.h>
#include <rsutils/string/from.h>
#include <src/core/time-service.h>
#include <src/core/frame-continuation.h>
#include <src/proc/y12i-to-y16y16.h>  // y12i_pixel
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <thread>

#ifdef RS2_USE_CUDA_ZEROCOPY
#include "cuda/cuda-frame-memory.h"  // rs_frame_zc_enabled
#endif


namespace librealsense {


// in sensor.cpp
void log_callback_end( uint32_t fps,
                       rs2_time_t callback_start_time,
                       rs2_time_t callback_end_time,
                       rs2_stream stream_type,
                       unsigned long long frame_number );


// Zero-copy capture: when the build has zero-copy enabled AND we are on an integrated GPU, the
// captured frame can point directly at the backend (V4L2) buffer instead of memcpy'ing it into a
// pool frame. The backend buffer is then released only when the frame is destroyed (deferred
// continuation), so the kernel/CPU can read it in place. Off in every other configuration ->
// behavior is byte-for-byte unchanged.
static bool capture_zerocopy_enabled()
{
#ifdef RS2_USE_CUDA_ZEROCOPY
    // Same switch the frame allocator uses, so capture and frame memory agree on one answer
    // and the integrated-GPU probe is dispatched to the right vendor for this build.
    return rs_frame_zc_enabled();
#else
    return false;
#endif
}

// Cap on how many backend buffers may be pinned by in-flight zero-copy frames at once.
// The V4L2 ring is small (default 4); never borrow so many that the camera can starve.
// When the cap is hit we fall back to the copy path for that frame, so the ring is never
// drained and the camera never stalls regardless of how long the app holds frames.
static constexpr int ZC_MAX_INFLIGHT = 2;


namespace {

// A stream captured from a pin, tracking its own frame numbers and timestamps
struct pin_stream
{
    std::shared_ptr< stream_profile_interface > profile;
    std::shared_ptr< stream_profile_base > base;
    unsigned long long last_frame_number = 0;
    rs2_time_t last_timestamp = 0;
    unsigned long long color_fn = 0;  // see update_per_stream_color_fn()
};

// Requests grouped by backend pin; a multiplexed pin holds several streams and is opened once for all of them
std::vector< std::vector< pin_stream > > group_by_pin( const stream_profiles & requests )
{
    // Groups stay in request order, so pins are committed in the order they always were; a map keyed by pin
    // would reorder them. The map only finds a pin's group.
    std::map< uint32_t, size_t > pin_to_group;
    std::vector< std::vector< pin_stream > > groups;
    for( auto && req : requests )
    {
        auto base = std::dynamic_pointer_cast< stream_profile_base >( req );
        auto const pin_index = base->get_backend_profile().pin_index;
        auto it = pin_to_group.find( pin_index );
        if( it == pin_to_group.end() )
        {
            it = pin_to_group.emplace( pin_index, groups.size() ).first;
            groups.emplace_back();
        }
        groups[it->second].push_back( { req, base } );
    }
    return groups;
}

// The stream a multiplexed-pin frame belongs to, re-stamping the frame with that stream's profile and history.
// Null when the frame cannot be attributed or belongs to a stream that was not requested.
pin_stream * attribute_frame( std::vector< pin_stream > & streams,
                              const uvc_sensor::frame_stream_resolver & resolver,
                              frame & fr,
                              bool & reported_unnamed )
{
    int index = -1;  // the resolver must name the stream; an unattributed frame is dropped
    if( ! resolver( &fr, index ) )
        return nullptr;
    if( index == -1 )
    {
        // A resolver bug repeats on every frame; report it once per open
        if( ! reported_unnamed )
            LOG_ERROR( "Frame stream resolver named no stream for a " << get_string( streams.front().base->get_stream_type() )
                       << " frame; dropping such frames" );
        reported_unnamed = true;
        return nullptr;
    }
    for( auto & stream : streams )
        if( stream.base->get_stream_index() == index )
        {
            fr.set_stream( stream.base );
            fr.additional_data.last_frame_number = stream.last_frame_number;
            fr.additional_data.last_timestamp = stream.last_timestamp;
            return &stream;
        }
    return nullptr;
}

}  // namespace


uvc_sensor::uvc_sensor( std::string const & name,
                        std::shared_ptr< platform::uvc_device > uvc_device,
                        std::unique_ptr< frame_timestamp_reader > timestamp_reader,
                        device * dev )
    : super( name, dev )
    , _device( std::move( uvc_device ) )
    , _user_count( 0 )
    , _timestamp_reader( std::move( timestamp_reader ) )
    , _gyro_counter(0)
    , _accel_counter(0)
{
    register_metadata( RS2_FRAME_METADATA_BACKEND_TIMESTAMP,
                       make_additional_data_parser( &frame_additional_data::backend_timestamp ) );
    register_metadata( RS2_FRAME_METADATA_RAW_FRAME_SIZE,
                       make_additional_data_parser( &frame_additional_data::raw_size ) );
}


uvc_sensor::~uvc_sensor()
{
    try
    {
        if( _is_streaming )
            uvc_sensor::stop();

        if( _is_opened )
            uvc_sensor::close();
    }
    catch( ... )
    {
        LOG_ERROR( "An error has occurred while stop_streaming()!" );
    }
}

void uvc_sensor::verify_supported_requests( const stream_profiles & requests ) const
{
    // This method's aim is to send a relevant exception message when a user tries to stream
    // twice the same stream (at least) with different configurations (fps, resolution).
    // Key by stream type AND index: a sensor may expose several streams of the same type -
    // those are distinct streams and must not be rejected.
    std::map< std::pair< rs2_stream, int >, uint32_t > requests_map;
    for( auto && req : requests )
    {
        requests_map[{ req->get_stream_type(), req->get_stream_index() }] = req->get_framerate();
    }

    if( requests_map.size() < requests.size() )
        throw( std::runtime_error( "Wrong configuration requested" ) );

    // D457 dev
    // taking into account that only with D457, streams GYRo and ACCEL will be
    // mapped as uvc instead of hid
    uint32_t gyro_fps = -1;
    uint32_t accel_fps = -1;
    for( auto it = requests_map.begin(); it != requests_map.end(); ++it )
    {
        if( it->first.first == RS2_STREAM_GYRO )
            gyro_fps = it->second;
        else if( it->first.first == RS2_STREAM_ACCEL )
            accel_fps = it->second;
        if( gyro_fps != -1 && accel_fps != -1 )
            break;
    }

    if( gyro_fps != -1 && accel_fps != -1 && gyro_fps != accel_fps )
    {
        throw( std::runtime_error(
            "Wrong configuration requested - GYRO and ACCEL streams' fps to be equal for this device" ) );
    }

    // A backend pin holds one configuration at a time, so two requests on the same pin coexist only as streams
    // multiplexed on that pin, in that one configuration.
    std::map< uint32_t, std::shared_ptr< stream_profile_interface > > requests_per_pin;
    for( auto && req : requests )
    {
        auto && req_base = std::dynamic_pointer_cast< stream_profile_base >( req );
        auto const & backend = req_base->get_backend_profile();
        auto inserted = requests_per_pin.emplace( backend.pin_index, req );
        if( inserted.second )
            continue;
        auto && other_base = std::dynamic_pointer_cast< stream_profile_base >( inserted.first->second );
        if( ! _multiplexed_pins.count( backend.pin_index ) || ! ( other_base->get_backend_profile() == backend ) )
            throw std::runtime_error( rsutils::string::from()
                                      << "Wrong configuration requested - " << inserted.first->second << " and " << req
                                      << " are served by the same hardware endpoint and cannot stream together" );
    }
}

// Only a multiplexed pin needs its frames attributed to streams; empty for any other pin
uvc_sensor::frame_stream_resolver uvc_sensor::multiplexed_pin_resolver( const stream_profile_base & profile ) const
{
    if( _multiplexed_pins.count( profile.get_backend_profile().pin_index ) )
        return _frame_stream_resolver;
    return {};
}

void uvc_sensor::open( const stream_profiles & requests )
{
    std::lock_guard< std::mutex > lock( _configure_lock );
    // An incremental sensor adds the requests to the streams already open; their pins keep streaming
    bool const adding = _is_opened && _incremental_streams;
    if( _is_streaming && ! adding )
        throw wrong_api_call_sequence_exception( "open(...) failed. UVC device is streaming!" );
    else if( _is_opened && ! adding )
        throw wrong_api_call_sequence_exception( "open(...) failed. UVC device is already opened!" );

    std::unique_ptr< power > on;
    auto all_requests = get_active_streams();
    if( adding )
    {
        for( auto && req : requests )
            for( auto && cfg : _internal_config )
                if( std::dynamic_pointer_cast< stream_profile_base >( req )->get_backend_profile().pin_index == cfg.pin_index )
                    throw wrong_api_call_sequence_exception( rsutils::string::from()
                                                             << req << " shares a hardware endpoint that is already open" );
    }
    else
    {
        on.reset( new power( std::dynamic_pointer_cast< uvc_sensor >( shared_from_this() ) ) );
        _source.init( _metadata_parsers );
        _source.set_sensor( _source_owner->shared_from_this() );
        _zc_inflight.clear();  // drained/read in close(); repopulated per stream below
    }
    all_requests.insert( all_requests.end(), requests.begin(), requests.end() );

    std::vector< platform::stream_profile > commited;

    verify_supported_requests( all_requests );
    update_per_stream_color_fn( all_requests );

    // Closes the pins committed so far, after a failure
    auto const undo_commits = [&]()
    {
        for( auto && profile : commited )
        {
            try
            {
                adding ? _device->close_pin( profile ) : _device->close( profile );  // the other pins keep streaming
            }
            catch( ... )
            {
            }
            _zc_inflight.erase( profile.pin_index );
        }
        update_per_stream_color_fn( get_active_streams() );
    };

    // A GMSL pin needs an owned buffer for padded rows and when callers retain driver buffers.
    bool const reserve_capture_storage = ! _is_opened && capture_zerocopy_enabled()
        && get_device().supports_info( RS2_CAMERA_INFO_CONNECTION_TYPE )
        && get_device().get_info( RS2_CAMERA_INFO_CONNECTION_TYPE ) == "GMSL";
    for( auto && streams : group_by_pin( requests ) )
    {
        auto && pin_profile = streams.front().base;  // a multiplexed pin's streams share one backend profile
        auto resolver = multiplexed_pin_resolver( *pin_profile );
        try
        {
            // Shared across the capture lambda and every deferred zero-copy release: counts
            // backend buffers currently pinned by in-flight zero-copy frames. shared_ptr so
            // it outlives the lambda if a frame is released later, on another thread.
            auto zc_inflight = std::make_shared< std::atomic< int > >( 0 );
            _zc_inflight[pin_profile->get_backend_profile().pin_index] = zc_inflight;  // drained before buffers are freed
            if( reserve_capture_storage )
                for( auto const & stream : streams )
                {
                    auto const format = stream.base->get_format();
                    bool const dual_raw16 = format == RS2_FORMAT_RAW16 && streams.size() > 1;
                    if( format != RS2_FORMAT_NV12 && format != RS2_FORMAT_Y8I && format != RS2_FORMAT_Z16 && ! dual_raw16 )
                        continue;
                    auto const & video = dynamic_cast< video_stream_profile_interface const & >( *stream.profile );
                    auto const type = stream.base->get_stream_type();
                    _source.reserve_frame( { type, stream.base->get_stream_index(), frame_source::stream_to_frame_types( type ) },
                                           compute_frame_expected_size( video.get_width(), video.get_height(), get_image_bpp( format ) ) );
                }
            _device->probe_and_commit(
                pin_profile->get_backend_profile(),
                [this, streams, resolver, zc_inflight, reported_unnamed = false](
                    platform::stream_profile p,
                    platform::frame_object f,
                    std::function< void() > continuation ) mutable
                {
                    const auto system_time = time_service::get_time();  // time frame was received from the backend

                    if( ! this->is_streaming() )
                    {
                        LOG_WARNING( "Frame received with streaming inactive,"
                                     << librealsense::get_string( streams.front().base->get_stream_type() )
                                     << streams.front().base->get_stream_index() << ", Arrived," << std::fixed
                                     << f.backend_time << " " << system_time );
                        return;
                    }

                    pin_stream * stream = &streams.front();
                    auto && fr = generate_frame_from_data( f,
                                                           system_time,
                                                           _timestamp_reader.get(),
                                                           stream->last_timestamp,
                                                           stream->last_frame_number,
                                                           stream->base );
                    // fr only holds the metadata; attribute it before alloc_frame below takes the frame from its
                    // stream's pool, and re-stamp it with that stream's history
                    if( resolver )
                    {
                        stream = attribute_frame( streams, resolver, *fr, reported_unnamed );
                        if( ! stream )
                        {
                            continuation();
                            return;
                        }
                    }
                    auto const & req_profile = stream->profile;
                    auto const & req_profile_base = stream->base;
                    auto & last_frame_number = stream->last_frame_number;
                    auto & last_timestamp = stream->last_timestamp;

                    auto timestamp_domain = _timestamp_reader->get_frame_timestamp_domain( fr );
                    auto bpp = get_image_bpp( req_profile_base->get_format() );
                    auto & frame_counter = fr->additional_data.frame_number;
                    auto & timestamp = fr->additional_data.timestamp;

                    // D457 development
                    size_t expected_size = 0;
                    auto && msp = As< motion_stream_profile, stream_profile_interface >( req_profile );
                    if( msp )
                    {
                        expected_size = sizeof( hid_mipi_data_32 );  // one IMU report; the rest of the buffer is padding
                        if( f.frame_size < expected_size )
                        {
                            LOG_ERROR( "Motion frame is " << f.frame_size << " bytes, expected at least " << expected_size );
                            continuation();
                            return;
                        }
                        //Motion stream on uvc is used only for mipi. Stream frame number counts gyro and accel together.
                        //We override it using 2 seperate counters.
                        auto stream_type = ((uint8_t *)f.pixels)[0];
                        if( stream_type == hid_mipi_accel )
                            fr->additional_data.frame_number = ++_accel_counter;
                        else if( stream_type == hid_mipi_gyro )
                            fr->additional_data.frame_number = ++_gyro_counter;
                        frame_counter = fr->additional_data.frame_number;
                    }

                    // Dual color streams share one hardware frame counter; give each its own
                    // per-stream software counter so the reported (hardware) FPS isn't doubled
                    // (see update_per_stream_color_fn). Mirrors the accel/gyro override above.
                    if( _per_stream_color_fn && req_profile_base->get_stream_type() == RS2_STREAM_COLOR )
                    {
                        // continues from the last number, so a stream switching counters never goes back
                        fr->additional_data.frame_number = stream->color_fn
                            = std::max( stream->color_fn, stream->last_frame_number ) + 1;
                        frame_counter = fr->additional_data.frame_number;
                    }

                    LOG_DEBUG( "FrameAccepted,"
                               << librealsense::get_string( req_profile_base->get_stream_type() ) << ",Counter,"
                               << std::dec << fr->additional_data.frame_number << ",Index,"
                               << req_profile_base->get_stream_index() << ",BackEndTS," << std::fixed << f.backend_time
                               << ",SystemTime," << std::fixed << system_time << " ,diff_ts[Sys-BE],"
                               << system_time - f.backend_time << ",TS," << std::fixed << timestamp << ",TS_Domain,"
                               << rs2_timestamp_domain_to_string( timestamp_domain ) << ",last_frame_number,"
                               << last_frame_number << ",last_timestamp," << last_timestamp );

                    if( frame_counter <= last_frame_number )
                        LOG_INFO( "Frame counter reset" );

                    last_frame_number = frame_counter;
                    last_timestamp = timestamp;

                    const auto && vsp = As< video_stream_profile, stream_profile_interface >( req_profile );
                    int width = vsp ? vsp->get_width() : 0;
                    int height = vsp ? vsp->get_height() : 0;

                    //assert( ( width * height ) % 8 == 0 ); //Not true for perception streams

                    // TODO: remove when adding confidence format
                    if( req_profile->get_stream_type() == RS2_STREAM_CONFIDENCE )
                        bpp = 4;

                    auto extension = frame_source::stream_to_frame_types( req_profile_base->get_stream_type() );
                    const bool is_perception
                        = ( extension == RS2_EXTENSION_OBJECT_DETECTION_FRAME || extension == RS2_EXTENSION_CUSTOM_NN_FRAME );
                    // The depth-mapping streams are the same case: the profile describes the
                    // occupancy canvas / point-cloud geometry, while the wire carries a framed
                    // payload with its own headers, so width*height*bpp is not its length.
                    const bool is_depth_mapping
                        = ( extension == RS2_EXTENSION_LABELED_POINTS )
                       || ( req_profile_base->get_stream_type() == RS2_STREAM_OCCUPANCY )
                       || ( req_profile_base->get_stream_type() == RS2_STREAM_POINT_CLOUD );

                    if( ! msp )
                        expected_size = compute_frame_expected_size( width, height, bpp );

                    // Compressed and perception streams carry variable-length payloads; copy the data as received.
                    if( val_in_range( req_profile_base->get_format(), { RS2_FORMAT_MJPEG, RS2_FORMAT_H264 } )
                        || is_perception || is_depth_mapping )
                    {
                        expected_size = f.frame_size;
                        fr->additional_data.raw_size = static_cast< uint32_t >( f.frame_size );
                    }

                    // D401 raw color (GMSL pBAA, USB pRAA) is packed MIPI RAW10 but sized at 16 bpp
                    // (unpacked) here; copy the packed payload verbatim, the rggb converter
                    // unpacks it downstream. Applies to any raw color frame (e.g. Depth + Color 2,
                    // a single color stream), not only the multi-color path.
                    if( req_profile_base->get_format() == RS2_FORMAT_RAW10
                        && req_profile_base->get_stream_type() == RS2_STREAM_COLOR )
                        expected_size = f.frame_size;

                    // The MIPI 64-byte width realignment path must copy (it rewrites the pixel
                    // layout into a tightly-packed buffer), so it is never eligible for zero-copy.
                    const bool align64 = ( ( width * bpp >> 3 ) % 64 != 0 && f.frame_size > expected_size );

                    // Zero-copy capture is taken only on the clean branch where the frame is a
                    // verbatim view of the backend buffer (sizes match exactly, not motion, not
                    // realigned) and we have not already pinned too many ring buffers.
                    const bool do_zc = capture_zerocopy_enabled()
                                       && ! msp  // split IMU reports share one buffer, requeued after the last copy (v4l-uvc-device.cpp)
                                       && ! is_depth_mapping && ! is_perception  // CPU-read payloads; GMSL capture memory is uncached
                                       && ! align64
                                       && expected_size == sizeof( uint8_t ) * f.frame_size
                                       && zc_inflight->load( std::memory_order_relaxed ) < ZC_MAX_INFLIGHT;
                    frame_holder fh = _source.alloc_frame(
                        { req_profile_base->get_stream_type(), req_profile_base->get_stream_index(), extension },
                        expected_size,
                        std::move( fr->additional_data ),
                        ! do_zc );  // requires_memory=false for zero-copy: the frame points at the backend buffer
                    auto diff = time_service::get_time() - system_time;
                    if( diff > 10 )
                        LOG_DEBUG( "!! Frame allocation took " << diff << " msec" );

                    bool zc_attached = false;
                    if( fh.frame )
                    {
                        if( do_zc )
                        {
                            // Point the frame at the backend buffer and defer its release
                            // (continuation -> VIDIOC_QBUF) until the frame is destroyed. The
                            // inflight counter is decremented in the same deferred release.
                            // Attach first and only count the buffer once the continuation is
                            // installed: constructing/attaching it can throw (std::function copy),
                            // and incrementing first would leak the in-flight slot on throw. On
                            // failure zc_attached stays false, so the copy path below returns the
                            // backend buffer via the trailing continuation() (no double release).
                            auto inflight = zc_inflight;
                            try
                            {
                                fh.frame->attach_continuation( frame_continuation(
                                    [continuation, inflight]() {
                                        continuation();
                                        inflight->fetch_sub( 1, std::memory_order_relaxed );
                                    },
                                    f.pixels ) );
                                zc_inflight->fetch_add( 1, std::memory_order_relaxed );
                                zc_attached = true;
                            }
                            catch( ... )
                            {
                                zc_attached = false;
                            }
                        }
                        // method should be limited to use of MIPI - not for USB
                        // the aim is to grab the data from a bigger buffer, which is aligned to 64 bytes,
                        // when the resolution's width is not aligned to 64
                        else if( align64 )
                        {
                            std::vector< uint8_t > pixels = align_width_to_64(
                                width, height, bpp, req_profile_base->get_format(), (uint8_t *)f.pixels );
                            // Clamp rather than trust the layout: a short repack would otherwise read past the buffer
                            if( pixels.size() < expected_size )
                                LOG_ERROR( "Realigned frame is " << pixels.size() << " bytes, expected " << expected_size );
                            memcpy( (void *)fh->get_frame_data(), pixels.data(), std::min( expected_size, pixels.size() ) );
                        }
                        else
                        {
                            // Y12I is sized at 32 bpp, for captures that pad each pixel; a smaller frame holds the
                            // 3-byte pixels as sent. Copy them packed; packed_size selects the 3-byte decoder.
                            size_t const y12i_line = size_t( width ) * sizeof( y12i_pixel );
                            size_t const y12i_stride
                                = f.line_stride >= y12i_line && size_t( f.line_stride ) * height <= f.frame_size
                                    ? f.line_stride
                                    : y12i_line;
                            if( req_profile_base->get_format() == RS2_FORMAT_Y12I && f.frame_size < expected_size
                                && y12i_stride * height <= f.frame_size )
                            {
                                expected_size = y12i_line * height;
                                if( y12i_stride == y12i_line )
                                    memcpy( (void *)fh->get_frame_data(), f.pixels, expected_size );
                                else
                                    for( int y = 0; y < height; ++y )
                                        memcpy( (uint8_t *)fh->get_frame_data() + y * y12i_line,
                                                (const uint8_t *)f.pixels + y * y12i_stride, y12i_line );
                                static_cast< librealsense::frame * >( fh.frame )->additional_data.packed_size
                                    = static_cast< uint32_t >( expected_size );
                            }
                            else
                            {
                                assert( is_perception || msp
                                        || expected_size == sizeof( uint8_t ) * f.frame_size );
                                memcpy( (void *)fh->get_frame_data(), f.pixels, expected_size );
                            }
                        }

                        auto && video = dynamic_cast< video_frame * >( fh.frame );
                        if( video )
                        {
                            video->assign( width, height, width * bpp / 8, bpp );
                        }

                        fh->set_timestamp_domain( timestamp_domain );
                        fh->set_stream( req_profile_base );

                        diff = time_service::get_time() - system_time;
                        if (diff > 10)
                            LOG_DEBUG("!! Frame memcpy took " << diff << " msec");
                    }

                    // Copy path: the OS buffer content has been copied, so release it ASAP.
                    // Zero-copy path: the frame now owns the backend buffer and will release it
                    // (via the deferred continuation attached above) when it is destroyed -- do
                    // NOT release it here or the camera would overwrite live frame data.
                    if( ! zc_attached )
                        continuation();

                    if (!fh.frame)
                    {
                        LOG_INFO("Dropped frame. alloc_frame(...) returned nullptr");
                        return;
                    }

                    if( fh->get_stream().get() )
                    {
                        // Gather info for logging the callback ended
                        auto fps = fh->get_stream()->get_framerate();
                        auto stream_type = fh->get_stream()->get_stream_type();
                        auto frame_number = fh->get_frame_number();

                        // Invoke first callback
                        auto callback_start_time = time_service::get_time();
                        auto callback = fh->get_owner()->begin_callback();
                        _source.invoke_callback( std::move( fh ) );

                        // Log callback ended
                        log_callback_end( fps, callback_start_time, time_service::get_time(), stream_type, frame_number );
                    }
                } );
        }
        catch( ... )
        {
            _zc_inflight.erase( pin_profile->get_backend_profile().pin_index );
            undo_commits();
            throw;
        }
        commited.push_back( pin_profile->get_backend_profile() );
    }

    if( adding )
    {
        try
        {
            _device->stream_on( [&]( const notification & n ) { _notifications_processor->raise_notification( n ); } );
            if( _is_streaming )
                _device->start_callbacks();
        }
        catch( ... )
        {
            undo_commits();
            throw;
        }
        _internal_config.insert( _internal_config.end(), commited.begin(), commited.end() );
        set_active_streams( all_requests );
        return;
    }

    _internal_config = commited;

    if( _on_open )
        _on_open( _internal_config );

    _power = std::move( on );
    _is_opened = true;

    try
    {
        _device->stream_on( [&]( const notification & n ) { _notifications_processor->raise_notification( n ); } );
    }
    catch( const backend_exception & )          // e.g. "Device or resource busy" - keep its type
    {
        for( auto && profile : _internal_config )
        {
            try
            {
                _device->close( profile );
            }
            catch( ... )
            {
            }
        }
        reset_streaming();
        _power.reset();
        _is_opened = false;

        throw;
    }
    catch( ... )
    {
        std::stringstream error_msg;
        error_msg << "\tFormats: \n";
        for( auto && profile : _internal_config )
        {
            rs2_format fmt = fourcc_to_rs2_format( profile.format );
            error_msg << "\t " << std::string( rs2_format_to_string( fmt ) ) << std::endl;
            try
            {
                _device->close( profile );
            }
            catch( ... )
            {
            }
        }
        error_msg << std::endl;
        reset_streaming();
        _power.reset();
        _is_opened = false;

        throw std::runtime_error( error_msg.str() );
    }
    if( Is< librealsense::global_time_interface >( _owner ) )
    {
        As< librealsense::global_time_interface >( _owner )->enable_time_diff_keeper( true );
    }
    set_active_streams( requests );
}

void uvc_sensor::close()
{
    std::lock_guard< std::mutex > lock( _configure_lock );
    if( _is_streaming )
        throw wrong_api_call_sequence_exception( "close() failed. UVC device is streaming!" );
    else if( ! _is_opened )
        throw wrong_api_call_sequence_exception( "close() failed. UVC device was not opened!" );

    drain_zero_copy_frames( _internal_config );

    for( auto && profile : _internal_config )
    {
        try  // Handle disconnect event
        {
            _device->close( profile );
        }
        catch( ... )
        {
        }
    }
    reset_streaming();
    if( Is< librealsense::global_time_interface >( _owner ) )
    {
        As< librealsense::global_time_interface >( _owner )->enable_time_diff_keeper( false );
    }
    _power.reset();
    _is_opened = false;
    set_active_streams( {} );
}

void uvc_sensor::enable_incremental_streams()
{
    if( ! std::dynamic_pointer_cast< platform::multi_pins_uvc_device >( _device ) )
        throw not_implemented_exception( "Adding and closing streams one by one needs a multi-pin device" );
    _incremental_streams = true;
}

void uvc_sensor::update_per_stream_color_fn( const stream_profiles & streams )
{
    // Color pins sharing one hardware frame counter (enable_software_color_frame_numbers) make each stream's
    // number jump by the color stream count: give each color stream its own counter while there are several
    _per_stream_color_fn = _sw_color_frame_numbers
                        && std::count_if( streams.begin(), streams.end(),
                                          []( const std::shared_ptr< stream_profile_interface > & sp )
                                          { return sp->get_stream_type() == RS2_STREAM_COLOR; } ) > 1;
}

void uvc_sensor::close_streams( const stream_profiles & profiles )
{
    // Called by the synthetic sensor, which closes the whole sensor instead when no stream would remain
    std::lock_guard< std::mutex > lock( _configure_lock );
    auto pin_of = []( const std::shared_ptr< stream_profile_interface > & p )
    { return std::dynamic_pointer_cast< stream_profile_base >( p )->get_backend_profile().pin_index; };
    auto remaining = get_active_streams();
    std::set< uint32_t > pins;
    for( auto && profile : profiles )
    {
        auto it = std::find( remaining.begin(), remaining.end(), profile );
        if( it == remaining.end() )
            throw invalid_value_exception( rsutils::string::from() << profile << " is not open" );
        pins.insert( pin_of( profile ) );
        remaining.erase( it );
    }
    for( auto && profile : remaining )
        if( pins.count( pin_of( profile ) ) )
            throw wrong_api_call_sequence_exception( rsutils::string::from()
                                                     << profile << " shares a hardware endpoint with the closed streams" );

    std::vector< platform::stream_profile > closing, kept;
    for( auto && cfg : _internal_config )
        ( pins.count( cfg.pin_index ) ? closing : kept ).push_back( cfg );
    // No new frame may borrow a buffer of these pins once the drain has started
    auto multi_pins = std::static_pointer_cast< platform::multi_pins_uvc_device >( _device );
    for( auto && profile : closing )
        multi_pins->stop_callbacks( profile );
    drain_zero_copy_frames( closing );
    for( auto && profile : closing )
    {
        try  // Handle disconnect event
        {
            _device->close_pin( profile );
        }
        catch( ... )
        {
        }
    }
    _internal_config = kept;
    update_per_stream_color_fn( remaining );
    set_active_streams( remaining );
}

// Zero-copy frames alias backend V4L2 buffers that are unmapped when a pin closes: wait (bounded) for the pins'
// in-flight zero-copy frames to be released first. No-op when none are in flight.
void uvc_sensor::drain_zero_copy_frames( const std::vector< platform::stream_profile > & pins )
{
    auto inflight_total = [&]()
    {
        int s = 0;
        for( auto & pin : pins )
        {
            auto it = _zc_inflight.find( pin.pin_index );
            if( it != _zc_inflight.end() )
                s += it->second->load( std::memory_order_relaxed );
        }
        return s;
    };
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 1 );
    while( inflight_total() > 0 && std::chrono::steady_clock::now() < deadline )
        std::this_thread::sleep_for( std::chrono::milliseconds( 5 ) );
    if( int remaining = inflight_total() )
        LOG_WARNING( "close(): " << remaining << " zero-copy frame(s) still held; release frames before close()" );
    for( auto & pin : pins )
        _zc_inflight.erase( pin.pin_index );
}


void uvc_sensor::register_pu( rs2_option id )
{
    register_option( id, std::make_shared< uvc_pu_option >( std::dynamic_pointer_cast< uvc_sensor >( shared_from_this() ), id ) );
}


void uvc_sensor::prepare_for_bulk_operation()
{
    acquire_power();
}

void uvc_sensor::finished_bulk_operation()
{
    release_power();
}

void uvc_sensor::register_xu( platform::extension_unit xu )
{
    _xus.push_back( std::move( xu ) );
}


void uvc_sensor::start( rs2_frame_callback_sptr callback )
{
    std::lock_guard< std::mutex > lock( _configure_lock );
    if( _is_streaming )
        throw wrong_api_call_sequence_exception( "start_streaming(...) failed. UVC device is already streaming!" );
    else if( ! _is_opened )
        throw wrong_api_call_sequence_exception( "start_streaming(...) failed. UVC device was not opened!" );

    raise_on_before_streaming_changes( true );  // Required to be just before actual start allow recording to work
    _source.set_callback( callback );
    _is_streaming = true;
    _device->start_callbacks();
}

void uvc_sensor::stop()
{
    std::lock_guard< std::mutex > lock( _configure_lock );
    if( ! _is_streaming )
        throw wrong_api_call_sequence_exception( "stop_streaming() failed. UVC device is not streaming!" );

    _is_streaming = false;
    _device->stop_callbacks();
    _timestamp_reader->reset();
    _gyro_counter = 0;
    _accel_counter = 0;
    raise_on_before_streaming_changes( false );
}

void uvc_sensor::reset_streaming()
{
    _source.flush();
    _source.reset();
    _timestamp_reader->reset();
}

void uvc_sensor::acquire_power()
{
    std::lock_guard< std::mutex > lock( _power_lock );
    if( _user_count.fetch_add( 1 ) == 0 )
    {
        try
        {
            _device->set_power_state( platform::D0 );
            for( auto && xu : _xus )
                _device->init_xu( xu );
        }
        catch( std::exception const & e )
        {
            _user_count.fetch_add( -1 );
            LOG_ERROR( "acquire_power failed: " << e.what() );
            throw;
        }
        catch( ... )
        {
            _user_count.fetch_add( -1 );
            LOG_ERROR( "acquire_power failed" );
            throw;
        }
    }
}

void uvc_sensor::release_power()
{
    std::lock_guard< std::mutex > lock( _power_lock );
    if( _user_count.fetch_add( -1 ) == 1 )
    {
        try
        {
            _device->set_power_state( platform::D3 );
        }
        catch( std::exception const & e )
        {
            // TODO may need to change the user-count?
            LOG_ERROR( "release_power failed: " << e.what() );
        }
        catch( ... )
        {
            // TODO may need to change the user-count?
            LOG_ERROR( "release_power failed" );
        }
    }
}

stream_profiles uvc_sensor::init_stream_profiles()
{
    std::unordered_set< std::shared_ptr< video_stream_profile > > video_profiles;
    // D457 development - only via mipi imu frames com from uvc instead of hid
    std::unordered_set< std::shared_ptr< motion_stream_profile > > motion_profiles;
    power on( std::dynamic_pointer_cast< uvc_sensor >( shared_from_this() ) );

    auto uvc_profiles = _device->get_profiles();
    for( auto && p : uvc_profiles )
    {
        const auto && rs2_fmt = fourcc_to_rs2_format( p.format );
        if( rs2_fmt == RS2_FORMAT_ANY )
            continue;

        // D457 development
        if( rs2_fmt == RS2_FORMAT_MOTION_XYZ32F )
        {
            // The IMU node may also offer a wider line that carries extra data (FW health reports); motion uses the narrowest
            if( std::any_of( uvc_profiles.begin(), uvc_profiles.end(), [&]( const platform::stream_profile & other ) {
                    return other.format == p.format && other.fps == p.fps && other.width < p.width; } ) )
                continue;

            auto profile = std::make_shared< platform::stream_profile_impl< motion_stream_profile > >( p );
            if( ! profile )
                throw librealsense::invalid_value_exception( "null pointer passed for argument \"profile\"." );

            profile->set_stream_type( fourcc_to_rs2_stream( p.format ) );
            profile->set_stream_index( 0 );
            profile->set_format( rs2_fmt );
            profile->set_framerate( p.fps );
            motion_profiles.insert( profile );
        }
        else
        {
            rs2_stream stream_type = fourcc_to_rs2_stream( p.format );
            std::vector< int > stream_indexes = { 0 };
            // Allow the device to remap type/index per pin (e.g. two identical M420 pins -> Color 1/2). Without this,
            // pins sharing {w,h,fps,format} would collapse to a single SDK profile in the set below.
            if( _stream_id_resolver )
                _stream_id_resolver( uvc_profiles, p, stream_type, stream_indexes );
            if( stream_indexes.empty() )
            {
                // A resolver bug; keep the pin visible rather than drop all its profiles
                LOG_ERROR( "Stream-id resolver gave no stream index for " << get_string( stream_type ) << " pin "
                           << p.pin_index << "; using index 0" );
                stream_indexes = { 0 };
            }
            if( stream_indexes.size() > 1 )
                _multiplexed_pins.insert( p.pin_index );

            // A multiplexed pin gets a profile per stream it carries, all opening the same backend profile
            for( int stream_index : stream_indexes )
            {
                auto profile = std::make_shared< platform::stream_profile_impl< video_stream_profile > >( p );
                if( ! profile )
                    throw librealsense::invalid_value_exception( "null pointer passed for argument \"profile\"." );

                profile->set_dims( p.width, p.height );
                profile->set_stream_type( stream_type );
                profile->set_stream_index( stream_index );
                profile->set_format( rs2_fmt );
                profile->set_framerate( p.fps );
                video_profiles.insert( profile );
            }
        }
    }

    stream_profiles result{ video_profiles.begin(), video_profiles.end() };
    result.insert( result.end(), motion_profiles.begin(), motion_profiles.end() );
    return result;
}


}  // namespace librealsense
