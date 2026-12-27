// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-reader.h"

#include <cstdlib>


namespace librealsense {
namespace health {


int64_t camera_clock::extend( uint32_t time_us, uint16_t session, host_time arrival )
{
    // Between sessions, a larger error than this means that the camera restarted
    constexpr int64_t MAX_SESSION_DRIFT_US = 5 * 1000 * 1000;

    int64_t result = time_us;
    bool restarted = ! _is_set;
    if( _is_set )
    {
        int64_t const predicted
            = _reference_us
            + std::chrono::duration_cast< std::chrono::microseconds >( arrival - _reference_arrival ).count();
        int64_t const error = int32_t( time_us - uint32_t( predicted ) );  // to the nearest wrap
        restarted = session != _session && std::llabs( error ) > MAX_SESSION_DRIFT_US;
        if( ! restarted && predicted + error >= 0 )
            result = predicted + error;
    }
    _session = session;
    if( restarted || result > _reference_us )
    {
        _is_set = true;
        _reference_us = result;
        _reference_arrival = arrival;
    }
    return result;
}


void report_reader::on_channel_started( rs2_health_channel channel )
{
    auto & tracker = _channels[channel];
    tracker.has_last = false;
    tracker.expect_restart = true;
    tracker.ignore_gap = false;
    tracker.pending_lost_items = tracker.pending_lost_reports = 0;
}


void report_reader::on_link_restarted()
{
    for( size_t i = 0; i < CHANNEL_COUNT; ++i )
        _channels[i].ignore_gap = i != RS2_HEALTH_CHANNEL_ERRORS;
}


std::unique_ptr< health_report > report_reader::read( const raw_report & data, host_time arrival )
{
    report_parser const parser( data );
    auto const & header = parser.header();
    auto & tracker = _channels[parser.channel()];

    if( tracker.has_last && tracker.last == data )
        return {};  // sent twice

    if( ! _has_session || header.session != _session )
    {
        _has_session = true;
        _session = header.session;
        for( auto & channel : _channels )
            channel.has_last = false;
    }

    if( tracker.has_last )
    {
        uint8_t const last_sequence = tracker.last[offsetof( report_header, sequence )];
        // A first report from before the channel was turned on may be followed by number 0
        bool const numbering_restarted = tracker.expect_restart && header.sequence == 0;
        if( ! numbering_restarted && ! tracker.ignore_gap )
            tracker.pending_lost_reports += uint8_t( header.sequence - last_sequence - 1 );
        tracker.expect_restart = false;
    }
    tracker.ignore_gap = false;
    tracker.last = data;
    tracker.has_last = true;
    tracker.pending_lost_items += header.lost_items;

    int64_t const report_time_us = _clock.extend( header.time_us, header.session, arrival );
    if( parser.is_empty() )
        return {};

    auto report = std::make_unique< health_report >();
    report->data = data;
    report->channel = parser.channel();
    report->timestamp = report_time_us / 1000.;
    std::swap( report->lost_items, tracker.pending_lost_items );
    std::swap( report->lost_reports, tracker.pending_lost_reports );
    report->logs = parser.logs();
    for( auto const & error : parser.errors() )
    {
        // Errors are older than their report, except for one that occurs while the report is being built
        constexpr uint32_t MAX_AHEAD_US = 1000 * 1000;
        uint32_t const ahead_us = error.time_us - header.time_us;
        int64_t const time_us = ahead_us < MAX_AHEAD_US ? report_time_us + ahead_us
                                                        : report_time_us - uint32_t( header.time_us - error.time_us );
        report->errors.push_back( { error.code, _describe_error( error.code ), time_us / 1000. } );
    }
    return report;
}


}  // namespace health
}  // namespace librealsense
