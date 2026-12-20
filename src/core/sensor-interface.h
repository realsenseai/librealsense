// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.

#pragma once

#include "info-interface.h"
#include "options-container.h"
#include "recommended-processing-blocks-interface.h"
#include "supported-embedded-filters-interface.h"

#include "tagged-profile.h"
#include "stream-profile.h"
#include <src/librealsense-exception.h>
#include <librealsense2/hpp/rs_types.hpp>

#include <vector>
#include <memory>
#include <unordered_map>


namespace librealsense {


class stream_profile_interface;
class device_interface;


class sensor_interface
    : public virtual info_interface
    , public virtual options_interface
    , public virtual recommended_proccesing_blocks_interface
    , public virtual supported_embedded_filters_interface
{
public:
    virtual ~sensor_interface() = default;

    virtual device_interface & get_device() = 0;

    using stream_profiles = std::vector< std::shared_ptr< stream_profile_interface > >;

    virtual stream_profiles get_stream_profiles( int tag = profile_tag::PROFILE_TAG_ANY ) const = 0;
    virtual stream_profiles get_active_streams() const = 0;
    virtual stream_profiles const & get_raw_stream_profiles() const = 0;

    virtual void open( const stream_profiles & requests ) = 0;

    // The formats the device can send a profile in, each of which this sensor converts into the profile's format; the
    // default first. A sensor that converts nothing returns the profile's own format.
    virtual std::vector< rs2_format > get_wire_formats( const stream_profile_interface & profile ) const;

    // Opens these profiles, each converted from the wire format given for it (RS2_FORMAT_ANY: as open() would)
    virtual void open_with_wire_formats( const stream_profiles & requests, const std::vector< rs2_format > & wire_formats );

    // Maps each request to the wire format the application asked for (requests given RS2_FORMAT_ANY are left out);
    // throws if a format is not one of get_wire_formats() for its request
    std::unordered_map< stream_profile, rs2_format > requested_wire_formats( const stream_profiles & requests,
                                                                             const std::vector< rs2_format > & wire_formats ) const;

    virtual void start( rs2_frame_callback_sptr callback ) = 0;
    virtual void stop() = 0;
    virtual void close() = 0;

    // Closes only these streams while the others keep streaming
    virtual void close_streams( const stream_profiles & )
    {
        throw wrong_api_call_sequence_exception( "Closing some of the streams is not supported by this sensor" );
    }

    // The streams running on the camera for this sensor
    virtual stream_profiles get_camera_active_streams() const { return get_active_streams(); }

    virtual bool is_streaming() const = 0;

    virtual rs2_notifications_callback_sptr get_notifications_callback() const = 0;
    virtual void register_notifications_callback( rs2_notifications_callback_sptr callback ) = 0;

    virtual int register_before_streaming_changes_callback( std::function< void( bool ) > callback ) = 0;
    virtual void unregister_before_start_callback( int token ) = 0;

    virtual rs2_frame_callback_sptr get_frames_callback() const = 0;
    virtual void set_frames_callback( rs2_frame_callback_sptr cb ) = 0;
};


}  // namespace librealsense
