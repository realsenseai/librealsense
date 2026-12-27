// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-report.h"

#include <src/fw-logs/fw-log-data.h>
#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <cstring>


namespace librealsense {
namespace health {


report_parser::report_parser( const raw_report & data )
    : _data( data )
{
    std::memcpy( &_header, data.data(), sizeof( _header ) );
    if( ! is_health_report( data.data(), data.size() ) )
        throw invalid_value_exception( rsutils::string::from()
                                       << "not a health report: ID " << int( _header.report_id ) << ", signature 0x"
                                       << std::hex << _header.signature );
    if( _header.version != REPORT_VERSION && _header.version != REPORT_VERSION_D500 )
        throw invalid_value_exception( rsutils::string::from()
                                       << "unsupported health report version " << int( _header.version ) );
    if( _header.payload_size > PAYLOAD_SIZE )
        throw invalid_value_exception( rsutils::string::from()
                                       << "health report payload of " << int( _header.payload_size ) << " bytes" );
}


std::vector< error_item > report_parser::errors() const
{
    std::vector< error_item > result;
    if( channel() != RS2_HEALTH_CHANNEL_ERRORS || is_empty() )
        return result;
    for( size_t offset = 0; offset + sizeof( data_item ) <= _header.payload_size; offset += sizeof( data_item ) )
    {
        data_item item;
        std::memcpy( &item, _data.data() + sizeof( report_header ) + offset, sizeof( item ) );
        if( item.is_valid )
            result.push_back( { uint8_t( item.value ), item.time_us } );  // codes above 127 use the sign bit
    }
    return result;
}


std::vector< std::vector< uint8_t > > report_parser::logs() const
{
    std::vector< std::vector< uint8_t > > result;
    if( channel() != RS2_HEALTH_CHANNEL_LOGS || is_empty() )
        return result;
    auto const begin = _data.data() + sizeof( report_header );
    auto const end = begin + _header.payload_size;
    for( auto record = begin; record < end; )
    {
        fw_logs::extended_fw_log_binary log;
        if( size_t( end - record ) < sizeof( log ) )
        {
            LOG_WARNING( "Health logs report ends with " << ( end - record ) << " bytes that are not a log record" );
            break;
        }
        std::memcpy( &log, record, sizeof( log ) );
        size_t size = sizeof( log ) + log.total_params_size_bytes;
        size_t const left = end - record;
        if( size > left )
        {
            // Padded to the size in its header, because the FW logs parser reads that much
            LOG_WARNING( "Health log record of " << size << " bytes was cut to " << left );
            result.emplace_back( record, end );
            result.back().resize( size );
            break;
        }
        result.emplace_back( record, record + size );
        record += size;
    }
    return result;
}


bool report_parser::temperature( rs2_health_temperature which, float & celsius ) const
{
    if( channel() != RS2_HEALTH_CHANNEL_TEMPERATURES || is_empty() || _header.payload_size < sizeof( temperatures_payload ) )
        return false;
    temperatures_payload payload;
    std::memcpy( &payload, _data.data() + sizeof( report_header ), sizeof( payload ) );
    auto const & item = payload.temperatures[which];
    if( ! item.is_valid )
        return false;
    celsius = item.value;
    return true;
}


}  // namespace health
}  // namespace librealsense
