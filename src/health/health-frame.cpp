// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-frame.h"

#include <src/core/notification.h>
#include <src/ds/d500/d500-private.h>
#include <src/ds/ds-device-common.h>
#include <src/librealsense-exception.h>
#include <rsutils/string/from.h>

#include <algorithm>


namespace librealsense {


health_frame::health_frame( health_frame && other )
    : frame( std::move( other ) )
{
}


health_frame & health_frame::operator=( health_frame && other )
{
    frame::operator=( std::move( other ) );
    std::lock_guard< std::mutex > lock( _content_mutex );
    _content.reset();
    return *this;
}


health::raw_report health_frame::get_raw() const
{
    health::raw_report raw;
    if( get_frame_data_size() != int( raw.size() ) )
        throw invalid_value_exception( rsutils::string::from() << "health frame of " << get_frame_data_size() << " bytes" );
    auto const data = get_frame_data();
    std::copy( data, data + raw.size(), raw.begin() );
    return raw;
}


health_frame::content const & health_frame::get_content() const
{
    std::lock_guard< std::mutex > lock( _content_mutex );
    if( ! _content )
    {
        auto const raw = get_raw();
        health::report_parser const parser( raw );
        auto parsed = std::unique_ptr< content >( new content{ parser.header().lost_items, {}, parser.logs() } );
        // The names that the error polling gives to its notifications
        ds_notification_decoder decoder( ds::d500_fw_error_report );
        for( auto const & item : parser.errors() )
        {
            // Errors are older than their report, except for one that occurs while the report is being built
            constexpr uint32_t MAX_AHEAD_US = 1000 * 1000;
            uint32_t const ahead_us = item.time_us - parser.header().time_us;
            double const offset_us = ahead_us < MAX_AHEAD_US ? double( ahead_us ) : -double( uint32_t( 0 ) - ahead_us );
            parsed->errors.push_back(
                { item.code, decoder.decode( item.code ).description, get_frame_timestamp() + offset_us / 1000. } );
        }
        _content = std::move( parsed );
    }
    return *_content;
}


unsigned health_frame::get_lost_reports() const
{
    rs2_metadata_type lost = 0;
    find_metadata( RS2_FRAME_METADATA_HEALTH_LOST_REPORTS, &lost );
    return unsigned( lost );
}


bool health_frame::get_temperature( rs2_health_temperature which, float & celsius ) const
{
    auto const raw = get_raw();
    return health::report_parser( raw ).temperature( which, celsius );
}


}  // namespace librealsense
