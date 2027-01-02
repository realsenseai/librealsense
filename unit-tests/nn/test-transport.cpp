// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/nn/nn-protocol.cpp
//#cmake:add-file ../../src/nn/nn-transport.cpp

#include "../catch.h"
#include <src/nn/nn-transport.h>
#include <src/librealsense-exception.h>
#include <rsutils/number/crc32.h>

#include <cmath>
#include <deque>
#include <map>
#include <string>

using namespace librealsense;
using Catch::Matchers::ContainsSubstring;
using std::chrono::milliseconds;


// A device scripted per test: chunk replies by index, a queue of NN_STATUS reads whose last entry repeats, and a table
// served in chunks of up to 1000 bytes
class fake_transport : public nn_transport
{
public:
    struct chunk
    {
        uint32_t param3;
        uint32_t param4;
        size_t size;
        uint8_t first;
    };

    // The total limit leaves the quick failures plenty of headroom on slow (e.g. instrumented) CI runners
    fake_transport() : nn_transport( { milliseconds( 1 ), milliseconds( 1000 ) } ) {}

    int32_t send_chunk( uint16_t, uint32_t, uint32_t param3, uint32_t param4, const uint8_t * data, size_t size ) override
    {
        chunks.push_back( { param3, param4, size, data[0] } );
        if( chunks.size() - 1 == lost_at_chunk )
            throw io_exception( "device disconnected" );
        auto it = chunk_errors.find( chunks.size() - 1 );
        return it == chunk_errors.end() ? 0 : it->second;
    }

    int32_t read_status( nn::status & status ) override
    {
        ++status_reads;
        if( status_error )
            return status_error;
        if( next_status )
            status = next_status();
        else
        {
            status = statuses.front();
            if( statuses.size() > 1 )
                statuses.pop_front();
        }
        return 0;
    }

    int32_t read_chunk( uint16_t table_id, uint32_t, uint32_t param3, uint32_t param4, std::vector< uint8_t > & out ) override
    {
        read_params.push_back( param4 );
        CHECK( table_id == nn::INFO_TABLE_ID );
        CHECK( param3 == nn::CUSTOM_SLOT );
        auto it = read_errors.find( read_params.size() - 1 );
        if( it != read_errors.end() )
            return it->second;
        size_t const offset = ( param4 & 0xFFFF ) * nn::CHUNK_SIZE;
        out.insert( out.end(), table.begin() + offset, table.begin() + std::min( table.size(), offset + nn::CHUNK_SIZE ) );
        return 0;
    }

    std::vector< chunk > chunks;
    std::vector< uint8_t > table;
    std::vector< uint32_t > read_params;
    std::map< size_t, int32_t > read_errors;
    std::map< size_t, int32_t > chunk_errors;
    size_t lost_at_chunk = SIZE_MAX;
    std::deque< nn::status > statuses;
    std::function< nn::status() > next_status;
    int32_t status_error = 0;
    size_t status_reads = 0;
};


static nn::status make_status( nn::upload_state state, uint32_t seq, uint8_t progress = 0, int32_t error = 0 )
{
    nn::status status = {};
    status.version = 0x0100;
    status.size = sizeof( status );
    status.state = state;
    status.progress = progress;
    status.error = error;
    status.upload_seq = seq;
    return status;
}


// Each byte holds its chunk index, so the chunks' order can be checked
static std::vector< uint8_t > make_table( size_t size )
{
    std::vector< uint8_t > table( size );
    for( size_t i = 0; i < size; ++i )
        table[i] = static_cast< uint8_t >( i / nn::CHUNK_SIZE );
    return table;
}


// Uploads a table and returns the exception message, or empty on success
static std::string upload( fake_transport & t, size_t size = 2501, std::vector< float > * progress = nullptr,
                           int slot = 0 )
{
    try
    {
        t.send_table( nn::PACKAGE_TABLE_ID, 1, slot, true, make_table( size ),
                      [&]( float p ) { if( progress ) progress->push_back( p ); } );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "upload and commit" )
{
    fake_transport t;
    t.statuses = { make_status( nn::upload_state::idle, 7 ),
                   make_status( nn::upload_state::validating, 8, 0 ),
                   make_status( nn::upload_state::writing_flash, 8, 50 ),
                   make_status( nn::upload_state::done, 8, 100 ) };
    std::vector< float > progress;
    CHECK( upload( t, 2501, &progress ) == "" );

    REQUIRE( t.chunks.size() == 3 );
    for( uint8_t i = 0; i < 3; ++i )
    {
        CHECK( t.chunks[i].param4 == ( 0x20000u | i ) );
        CHECK( t.chunks[i].first == i );
    }
    CHECK( t.chunks[0].size == 1000 );
    CHECK( t.chunks[2].size == 501 );

    // 90% for the chunks; past it only once the device writes flash, and 1.0 once done
    std::vector< float > const expected = { 0.3f, 0.6f, 0.9f, 0.95f, 1.f };
    REQUIRE( progress.size() == expected.size() );
    for( size_t i = 0; i < expected.size(); ++i )
        CHECK( std::abs( progress[i] - expected[i] ) < 1e-5f );
}


TEST_CASE( "slot 2" )
{
    SECTION( "every chunk carries slot 2 with activate" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::done, 8, 100 ) };
        CHECK( upload( t, 2501, nullptr, 2 ) == "" );
        REQUIRE( t.chunks.size() == 3 );
        for( auto const & c : t.chunks )
            CHECK( c.param3 == 0x10002 );
    }
    SECTION( "FW without slot 2 refuses the first chunk with -1" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ) };
        t.chunk_errors[0] = -1;
        CHECK_THROWS_AS( t.send_table( nn::PACKAGE_TABLE_ID, 1, 2, true, make_table( 2501 ), {} ),
                         not_implemented_exception );
        CHECK( t.chunks.size() == 1 );
        t.chunks.clear();
        CHECK_THAT( upload( t, 2501, nullptr, 2 ),
                    ContainsSubstring( "Custom NN upload is not supported by this camera's firmware" ) );
    }
    SECTION( "package errors come in the commit, worded for slot 2" )
    {
        // No earlier read of this upload showed it before the flash write: not claimed unchanged
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::error, 8, 0, -65 ) };
        CHECK_THAT( upload( t, 2501, nullptr, 2 ),
                    ContainsSubstring( "not signed" ) && ContainsSubstring( "(-65)" ) && ! ContainsSubstring( "unchanged" ) );

        fake_transport weights_only;
        weights_only.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::validating, 8, 10 ),
                                  make_status( nn::upload_state::error, 8, 10, -5 ) };
        CHECK_THAT( upload( weights_only, 2501, nullptr, 2 ),
                    ContainsSubstring( "network library" ) && ContainsSubstring( "dense strides" )
                        && ContainsSubstring( "(-5)" ) && ContainsSubstring( "unchanged" ) );
    }
    SECTION( "an incomplete upload names the custom network" )
    {
        fake_transport lost;
        lost.statuses = { make_status( nn::upload_state::idle, 7 ) };
        lost.lost_at_chunk = 2;
        CHECK_THAT( upload( lost, 2501, nullptr, 2 ),
                    ContainsSubstring( "no custom network" ) && ! ContainsSubstring( "detection model" ) );

        fake_transport refused;
        refused.next_status = [&]
        {
            refused.status_error = -21;  // from the next read on
            return make_status( nn::upload_state::idle, 7 );
        };
        CHECK_THAT( upload( refused, 2501, nullptr, 2 ),
                    ContainsSubstring( "no custom network" ) && ContainsSubstring( "allocate resources" ) );
    }
    SECTION( "-1 on slot 0 keeps its message" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ) };
        t.chunk_errors[0] = -1;
        CHECK_THAT( upload( t, 2501, nullptr, 0 ), ContainsSubstring( "invalid command (-1)" ) );
    }
}


TEST_CASE( "refused before the first chunk" )
{
    fake_transport busy;
    busy.statuses = { make_status( nn::upload_state::writing_flash, 3 ) };
    CHECK_THROWS_AS( busy.send_table( nn::PACKAGE_TABLE_ID, 1, 0, true, make_table( 10 ), {} ), io_exception );
    CHECK_THAT( upload( busy ), ContainsSubstring( "another upload" ) );
    CHECK( busy.chunks.empty() );

    fake_transport unsupported;
    unsupported.status_error = -12;
    CHECK_THROWS_AS( unsupported.send_table( nn::PACKAGE_TABLE_ID, 1, 0, true, make_table( 10 ), {} ), not_implemented_exception );
    CHECK( unsupported.chunks.empty() );
}


TEST_CASE( "device errors" )
{
    SECTION( "on a chunk: the upload stops there" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ) };
        t.chunk_errors[1] = -6;
        CHECK_THROWS_AS( t.send_table( nn::PACKAGE_TABLE_ID, 1, 0, true, make_table( 2501 ), {} ), invalid_value_exception );
        CHECK( t.chunks.size() == 2 );
        CHECK( t.status_reads == 1 );
        t.chunks.clear();
        CHECK_THAT( upload( t ), ContainsSubstring( "CRC mismatch (-6)" ) && ContainsSubstring( "model on the camera is unchanged" ) );
    }
    SECTION( "refused while validating: the model is kept, and progress stays at 0.9" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::validating, 8, 10 ),
                       make_status( nn::upload_state::error, 8, 10, -6 ) };
        std::vector< float > progress;
        CHECK_THAT( upload( t, 2501, &progress ),
                    ContainsSubstring( "CRC mismatch (-6)" ) && ContainsSubstring( "model on the camera is unchanged" ) );
        REQUIRE( ! progress.empty() );
        CHECK( progress.back() <= nn::SENT_PROGRESS );
    }
    SECTION( "device lost on a chunk: the model is unchanged" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ) };
        t.lost_at_chunk = 1;
        CHECK_THAT( upload( t ), ContainsSubstring( "interrupted" ) && ContainsSubstring( "unchanged" )
                                     && ContainsSubstring( "device disconnected" ) );
        CHECK( t.chunks.size() == 2 );
    }
    SECTION( "device lost on the last chunk: it may be committing" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ) };
        t.lost_at_chunk = 2;
        CHECK_THAT( upload( t ), ContainsSubstring( "did not complete" ) && ContainsSubstring( "device disconnected" ) );
        CHECK( t.chunks.size() == 3 );
    }
    SECTION( "a failed read since the last pre-write state: not claimed unchanged" )
    {
        fake_transport t;
        t.next_status = [&]
        {
            if( t.status_reads == 3 )
                throw io_exception( "timed out" );  // e.g. queued behind a calibration write for the whole flash write
            return t.status_reads == 1 ? make_status( nn::upload_state::idle, 7 )
                 : t.status_reads == 2 ? make_status( nn::upload_state::validating, 8, 10 )
                                       : make_status( nn::upload_state::error, 8, 0, -5 );
        };
        CHECK_THAT( upload( t ), ContainsSubstring( "(-5)" ) && ! ContainsSubstring( "unchanged" ) );
    }
    SECTION( "in the commit" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::error, 8, 40, -15 ) };
        CHECK_THAT( upload( t ), ContainsSubstring( "writing the model to the camera failed" ) && ContainsSubstring( "(-15)" )
                                     && ! ContainsSubstring( "unchanged" ) );
    }
    SECTION( "after the commit progress reached 100: never reported as complete" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::activating, 8, 100 ),
                       make_status( nn::upload_state::error, 8, 100, -5 ) };
        std::vector< float > progress;
        // Seen writing: the stored model may already be replaced
        CHECK_THAT( upload( t, 2501, &progress ), ContainsSubstring( "(-5)" ) && ! ContainsSubstring( "unchanged" ) );
        REQUIRE( ! progress.empty() );
        CHECK( progress.back() < 1.f );
    }
}


TEST_CASE( "upload sequence number" )
{
    SECTION( "a leftover result from the previous upload is ignored" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::done, 7 ), make_status( nn::upload_state::done, 7 ),
                       make_status( nn::upload_state::error, 8, 0, -6 ) };
        CHECK_THAT( upload( t ), ContainsSubstring( "CRC mismatch (-6)" ) );
        CHECK( t.status_reads == 3 );
    }
    SECTION( "status of another upload is ignored" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::done, 7 ), make_status( nn::upload_state::error, 3, 0, -5 ),
                       make_status( nn::upload_state::done, 8 ) };
        CHECK( upload( t ) == "" );
        CHECK( t.status_reads == 3 );
    }
    SECTION( "wraps" )
    {
        fake_transport t;
        t.statuses = { make_status( nn::upload_state::idle, 0xFFFFFFFF ), make_status( nn::upload_state::done, 0 ) };
        CHECK( upload( t ) == "" );
    }
}


TEST_CASE( "long commit and lost device" )
{
    fake_transport t;
    auto const start = std::chrono::steady_clock::now();
    auto elapsed = [&] { return std::chrono::steady_clock::now() - start; };

    SECTION( "progress stays 0 for the whole flash write" )
    {
        t.next_status = [&]
        {
            return t.status_reads == 1  ? make_status( nn::upload_state::idle, 7 )
                 : t.status_reads < 30  ? make_status( nn::upload_state::writing_flash, 8 )
                                        : make_status( nn::upload_state::done, 8, 100 );
        };
        CHECK( upload( t ) == "" );
        CHECK( t.status_reads == 30 );
    }
    SECTION( "never completes" )
    {
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::writing_flash, 8 ) };
        CHECK_THAT( upload( t ), ContainsSubstring( "did not complete" ) );
        CHECK( elapsed() >= milliseconds( 1000 ) );
    }
    SECTION( "device restarted: its status no longer matches the upload" )
    {
        t.statuses = { make_status( nn::upload_state::idle, 7 ), make_status( nn::upload_state::idle, 0 ) };
        CHECK_THAT( upload( t ), ContainsSubstring( "did not complete" ) );
        CHECK( elapsed() >= milliseconds( 1000 ) );
    }
    SECTION( "command timeouts while writing: still busy" )
    {
        t.next_status = [&]
        {
            if( t.status_reads > 2 && t.status_reads < 6 )
                throw io_exception( "timed out" );
            return t.status_reads == 1  ? make_status( nn::upload_state::idle, 7 )
                 : t.status_reads < 8   ? make_status( nn::upload_state::writing_flash, 8 )
                                        : make_status( nn::upload_state::done, 8, 100 );
        };
        CHECK( upload( t ) == "" );
        CHECK( elapsed() < milliseconds( 1000 ) );
    }
    SECTION( "device lost while polling" )
    {
        t.next_status = [&]
        {
            if( t.status_reads > 2 )
                throw io_exception( "device disconnected" );
            return make_status( t.status_reads == 1 ? nn::upload_state::idle : nn::upload_state::writing_flash,
                                t.status_reads == 1 ? 7 : 8 );
        };
        CHECK_THAT( upload( t ), ContainsSubstring( "no detection model" ) && ContainsSubstring( "device disconnected" ) );
        CHECK( elapsed() >= milliseconds( 1000 ) );
    }
    SECTION( "status read refused while polling" )
    {
        t.next_status = [&]
        {
            t.status_error = -21;  // from the next read on
            return make_status( nn::upload_state::idle, 7 );
        };
        CHECK_THAT( upload( t ), ContainsSubstring( "did not complete" ) && ContainsSubstring( "allocate resources" ) );
        CHECK( t.status_reads == 2 );
    }
}


// An NN_INFO table whose metadata is `size` bytes of a JSON string
static std::vector< uint8_t > make_info_table( size_t size )
{
    std::string metadata = "\"" + std::string( size - 2, 'x' ) + "\"";
    nn::info block = {};
    block.size = sizeof( block );
    block.present = 1;
    block.generation = rsutils::number::calc_crc32( (const uint8_t *)metadata.data(), metadata.size() );
    block.metadata_size = uint32_t( size );
    std::vector< uint8_t > payload( (const uint8_t *)&block, (const uint8_t *)&block + sizeof( block ) );
    payload.insert( payload.end(), metadata.begin(), metadata.end() );
    return nn::build_table( nn::INFO_TABLE_ID, payload.data(), payload.size() );
}


static std::string read_info_error( fake_transport & t )
{
    try
    {
        t.read_info( nn::CUSTOM_SLOT );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "model info read" )
{
    fake_transport t;
    SECTION( "in one chunk" )
    {
        t.table = make_info_table( 900 );
        CHECK( t.read_info( nn::CUSTOM_SLOT ).metadata.size() == 900 );
        CHECK( t.read_params == std::vector< uint32_t >{ 0 } );
    }
    SECTION( "in chunks" )
    {
        // 16 + 24 + 2500 bytes: the first chunk's header gives the size, then chunks 1 and 2 of 3
        t.table = make_info_table( 2500 );
        CHECK( t.read_info( nn::CUSTOM_SLOT ).metadata.size() == 2500 );
        CHECK( t.read_params == std::vector< uint32_t >{ 0, 0x20001, 0x20002 } );
    }
    SECTION( "a chunk refused" )
    {
        t.table = make_info_table( 2500 );
        t.read_errors[1] = -21;
        CHECK_THAT( read_info_error( t ), ContainsSubstring( "description failed" ) && ContainsSubstring( "(-21)" ) );
        CHECK( t.read_params.size() == 2 );
    }
    SECTION( "not supported" )
    {
        // -1 invalid command, -12 table id not valid, -19 command not supported
        for( int32_t code : { -1, -12, -19 } )
        {
            CAPTURE( code );
            fake_transport fw;
            fw.read_errors[0] = code;
            CHECK_THROWS_AS( fw.read_info( nn::CUSTOM_SLOT ), not_implemented_exception );
            fake_transport again;
            again.read_errors[0] = code;
            CHECK_THAT( read_info_error( again ), ContainsSubstring( "doesn't describe" ) );
        }
    }
}
