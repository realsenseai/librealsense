// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "nn-transport.h"

#include <src/librealsense-exception.h>
#include <src/ds/d500/d500-types/common.h>

#include <rsutils/string/from.h>

#include <algorithm>
#include <thread>

namespace librealsense {


void nn_transport::send_table( uint16_t table_id, uint32_t param1, int slot, bool activate,
                               const std::vector< uint8_t > & table, const progress_callback & progress )
{
    uint32_t const param3 = nn::slot_param( slot, activate );
    size_t const n_chunks = nn::chunk_count( table.size() );
    if( ! n_chunks || n_chunks > nn::MAX_CHUNKS )
        throw invalid_value_exception( rsutils::string::from() << "invalid NN table size " << table.size() );

    auto const before = get_status( slot );
    if( nn::is_busy( before.state ) )
        throw io_exception( std::string( "NN upload failed: " ) + nn::BUSY_MESSAGE );

    for( size_t i = 0; i < n_chunks; ++i )
    {
        size_t const offset = i * nn::CHUNK_SIZE;
        int32_t err;
        try
        {
            err = send_chunk( table_id, param1, param3, nn::chunk_param( n_chunks, i ), table.data() + offset,
                              std::min( nn::CHUNK_SIZE, table.size() - offset ) );
        }
        catch( std::exception const & e )
        {
            // The device writes nothing before the last chunk, but it may already have that one and be committing
            throw io_exception( rsutils::string::from()
                                << ( i + 1 < n_chunks ? nn::INTERRUPTED_MESSAGE : nn::incomplete_message( slot ) ) << " ("
                                << e.what() << ")" );
        }
        if( err )
            nn::throw_error( err, slot, true );
        if( progress )
            progress( ( i + 1.f ) / n_chunks * nn::SENT_PROGRESS );
    }

    // The device validates the package after the last chunk, then writes it to flash
    wait_for_commit( before.upload_seq, slot, progress );
    if( progress )
        progress( 1.f );
}


nn::stored_model nn_transport::read_info( int slot )
{
    // The first chunk's header gives the table size, which says how many chunks follow
    std::vector< uint8_t > table;
    int32_t err = read_chunk( nn::INFO_TABLE_ID, nn::STATUS_REGION, uint32_t( slot ), 0, table );
    if( ! err && table.size() >= sizeof( table_header ) )
    {
        size_t const total = sizeof( table_header ) + reinterpret_cast< const table_header * >( table.data() )->get_table_size();
        size_t const n_chunks = nn::chunk_count( total );
        for( size_t i = 1; ! err && table.size() < total && i < n_chunks; ++i )
            err = read_chunk( nn::INFO_TABLE_ID, nn::STATUS_REGION, uint32_t( slot ), nn::chunk_param( n_chunks, i ), table );
    }
    if( err == -1 )
        throw not_implemented_exception( "This camera's firmware doesn't describe Custom NN models" );
    if( err )
        throw invalid_value_exception( rsutils::string::from() << "Reading the NN model description failed: "
                                                               << nn::error_message( err, slot ) << " (" << err << ")" );
    return nn::parse_info( table );
}


nn::status nn_transport::get_status( int slot )
{
    nn::status status;
    if( auto err = read_status( status ) )
        nn::throw_error( err, slot, false );
    return status;
}


// The last chunk's reply comes before the commit, which outlasts the 1 s XU reply window: the device reports its
// progress and result in NN_STATUS. It increments upload_seq on chunk 0, so only that number is this upload's: a
// status with the earlier one is a leftover result.
// Only a total limit: progress moves in steps seconds apart. A read that throws is retried: the device holds commands queued
// behind a calibration write for the whole flash write, past the HWM timeout, and that looks the same as a lost device.
void nn_transport::wait_for_commit( uint32_t seq_before, int slot, const progress_callback & progress )
{
    auto const start = std::chrono::steady_clock::now();
    std::string failure;
    // The stored model is known to be kept only while the last good read of this upload showed a state before the flash
    // write and no read failed since: reads can fail for the whole write. The write itself failing is -15.
    bool before_write = false;
    while( true )
    {
        nn::status status;
        int32_t err = 0;
        bool read = false;
        try
        {
            err = read_status( status );
            read = true;
            failure.clear();
        }
        catch( std::exception const & e )
        {
            failure = e.what();
            before_write = false;
        }
        // An error code is the device answering, not a timeout
        if( err )
            throw io_exception( nn::incomplete_message( slot ) + " (" + nn::error_message( err, slot ) + ")" );
        if( read && status.upload_seq == seq_before + 1 )
        {
            if( status.state == nn::upload_state::done )
                return;
            if( status.state == nn::upload_state::error )
                nn::throw_error( status.error, slot, before_write && status.error != -15 );
            before_write = status.state < nn::upload_state::writing_flash;
            // Past 0.9 only once the device writes flash, and 1.0 only once done
            if( ! before_write && progress )
                progress( nn::SENT_PROGRESS + 0.001f + 0.00098f * std::min< uint8_t >( status.progress, 99 ) );
        }
        if( std::chrono::steady_clock::now() - start > _timing.commit_timeout )
            throw io_exception( failure.empty() ? nn::incomplete_message( slot )
                                                : nn::incomplete_message( slot ) + " (" + failure + ")" );
        std::this_thread::sleep_for( _timing.poll_interval );
    }
}

}  // namespace librealsense
