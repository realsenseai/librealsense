// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/nn/nn-protocol.cpp
//#cmake:add-file ../../src/nn/nn-loader.cpp

#include "../catch.h"
#include <src/nn/nn-protocol.h>
#include <src/nn/nn-loader.h>
#include <src/librealsense-exception.h>

#include <cstddef>
#include <cstring>
#include <string>

using namespace librealsense;
using Catch::Matchers::ContainsSubstring;


TEST_CASE( "chunk numbering" )
{
    CHECK( nn::chunk_count( 0 ) == 0 );
    CHECK( nn::chunk_count( 1 ) == 1 );
    CHECK( nn::chunk_count( 1000 ) == 1 );
    CHECK( nn::chunk_count( 1001 ) == 2 );

    CHECK( nn::chunk_param( 1, 0 ) == 0 );
    CHECK( nn::chunk_param( 2, 1 ) == 0x00010001 );
    CHECK( nn::chunk_param( 3, 1 ) == 0x00020001 );

    // The largest file fills exactly 65,536 chunks
    CHECK( nn::chunk_count( nn::MAX_FILE_SIZE + nn::TABLE_HEADER_SIZE ) == nn::MAX_CHUNKS );
    CHECK( nn::chunk_count( nn::MAX_FILE_SIZE + 1 + nn::TABLE_HEADER_SIZE ) == nn::MAX_CHUNKS + 1 );
    CHECK( nn::chunk_param( nn::MAX_CHUNKS, 0 ) == 0xFFFF0000 );
    CHECK( nn::chunk_param( nn::MAX_CHUNKS, nn::MAX_CHUNKS - 1 ) == 0xFFFFFFFF );

    CHECK( nn::target_param( RS2_NN_TARGET_FLASH ) == 1 );
    CHECK( nn::target_param( RS2_NN_TARGET_DDR ) == 2 );
    CHECK( nn::slot_param( 0, true ) == 0x10000 );
    CHECK( nn::slot_param( 2, true ) == 0x10002 );
    CHECK( nn::slot_param( 3, false ) == 3 );
}


TEST_CASE( "table header" )
{
    std::string const file = "123456789";
    auto table = nn::build_table( nn::PACKAGE_TABLE_ID, reinterpret_cast< const uint8_t * >( file.data() ), file.size() );
    REQUIRE( table.size() == nn::TABLE_HEADER_SIZE + file.size() );

    auto u16 = [&]( size_t offset ) { uint16_t v; std::memcpy( &v, table.data() + offset, sizeof( v ) ); return v; };
    auto u32 = [&]( size_t offset ) { uint32_t v; std::memcpy( &v, table.data() + offset, sizeof( v ) ); return v; };
    // Version 0x0100 as bytes 00 01, as FW sends it in NN_STATUS
    CHECK( table[0] == 0x00 );
    CHECK( table[1] == 0x01 );
    CHECK( u16( 2 ) == nn::PACKAGE_TABLE_ID );
    CHECK( u32( 4 ) == file.size() );
    CHECK( u32( 8 ) == 0 );
    CHECK( u32( 12 ) == 0xCBF43926 );  // CRC-32/ISO-HDLC check value
    CHECK( std::string( table.begin() + nn::TABLE_HEADER_SIZE, table.end() ) == file );
}


TEST_CASE( "upload arguments" )
{
    CHECK_NOTHROW( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 0, true ) );
    CHECK_NOTHROW( validate_nn_upload_args( nn::MAX_FILE_SIZE, RS2_NN_TARGET_FLASH, 0, true ) );
    CHECK_NOTHROW( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 2, true ) );
    CHECK_NOTHROW( validate_nn_upload_args( nn::MAX_FILE_SIZE, RS2_NN_TARGET_FLASH, 2, true ) );

    CHECK_THROWS_AS( validate_nn_upload_args( 0, RS2_NN_TARGET_FLASH, 0, true ), invalid_value_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( nn::MAX_FILE_SIZE + 1, RS2_NN_TARGET_FLASH, 0, true ), invalid_value_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 0, RS2_NN_TARGET_FLASH, 2, true ), invalid_value_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_DDR, 0, true ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_DDR, 2, true ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 0, false ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 2, false ), not_implemented_exception );
    for( int slot : { -1, 1, 3, 0x10000 } )
        CHECK_THROWS_MATCHES( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, slot, true ), not_implemented_exception,
                              Catch::Matchers::Message( "NN upload: slot " + std::to_string( slot ) + " is not supported" ) );
}


TEST_CASE( "NN streams" )
{
    CHECK( is_nn_stream( RS2_STREAM_OBJECT_DETECTION ) );
    CHECK( is_nn_stream( RS2_STREAM_CUSTOM_NN ) );
    // Occupancy and the other depth-derived streams don't run a network: an upload is allowed while they stream
    for( auto stream : { RS2_STREAM_OCCUPANCY, RS2_STREAM_LABELED_POINT_CLOUD, RS2_STREAM_POINT_CLOUD, RS2_STREAM_DEPTH,
                         RS2_STREAM_COLOR, RS2_STREAM_INFRARED, RS2_STREAM_SAFETY } )
    {
        CAPTURE( stream );
        CHECK_FALSE( is_nn_stream( stream ) );
    }
}


static std::string thrown_message( int32_t code, int slot = 0 )
{
    try
    {
        nn::throw_error( code, slot, false );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "error mapping" )
{
    CHECK_THROWS_AS( nn::throw_error( -1, 0, false ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -4, 0, false ), not_implemented_exception );
    CHECK_THAT( thrown_message( -4 ), ContainsSubstring( "locked" ) );
    CHECK_THROWS_AS( nn::throw_error( -12, 0, false ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -19, 0, false ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -10, 0, false ), invalid_value_exception );
    CHECK_THAT( thrown_message( -10 ), ContainsSubstring( "too large for this camera's model slot" ) && ContainsSubstring( "(-10)" ) );
    CHECK_THROWS_AS( nn::throw_error( -34, 0, false ), not_implemented_exception );
    CHECK_THAT( thrown_message( -34 ), ContainsSubstring( "locked" ) );
    CHECK_THAT( nn::error_message( -1, 0 ), ContainsSubstring( "invalid command" ) );
    CHECK_THAT( nn::error_message( -5, 0 ),
                ContainsSubstring( "not valid for this camera" ) && ContainsSubstring( "converted for" ) );
    CHECK_THAT( nn::error_message( -15, 0 ), ContainsSubstring( "no detection model" ) );
    CHECK_THAT( nn::error_message( -19, 0 ), ContainsSubstring( "package is not supported" ) );
    CHECK_THAT( nn::error_message( -21, 0 ), ContainsSubstring( "allocate resources" ) );
    CHECK_THAT( nn::error_message( -41, 0 ), ContainsSubstring( "busy" ) );
    CHECK( nn::error_message( -99, 0 ) == "device error -99" );
}


TEST_CASE( "slot-2 error mapping" )
{
    // FW without slot 2 answers a slot-2 upload with -1
    CHECK_THROWS_AS( nn::throw_error( -1, 2, false ), not_implemented_exception );
    CHECK_THAT( thrown_message( -1, 2 ), ContainsSubstring( "Custom NN upload is not supported by this camera's firmware" ) );
    CHECK_THAT( thrown_message( -1, 0 ), ContainsSubstring( "invalid command (-1)" ) );
    // Unsigned package
    CHECK_THAT( thrown_message( -65, 2 ), ContainsSubstring( "not signed" ) && ContainsSubstring( "signed with the camera's key" )
                                              && ContainsSubstring( "(-65)" ) );
    for( int32_t code : { -65, -5, -10 } )
    {
        CAPTURE( code );
        CHECK_THROWS_AS( nn::throw_error( code, 2, false ), invalid_value_exception );
    }
    // -5 and -10 cover more causes on slot 2, and keep their weights wording on slot 0
    CHECK_THAT( thrown_message( -5, 2 ), ContainsSubstring( "network library" ) && ContainsSubstring( "s16" )
                                             && ContainsSubstring( "416 x 416" ) && ContainsSubstring( "unzipped" ) && ContainsSubstring( "dense strides" )
                                             && ContainsSubstring( "(-5)" ) );
    CHECK_THAT( thrown_message( -5, 0 ), ContainsSubstring( "converted for" ) && ! ContainsSubstring( "s16" ) );
    CHECK_THAT( thrown_message( -10, 2 ), ContainsSubstring( "3 MiB" ) && ContainsSubstring( "scratch" )
                                              && ContainsSubstring( "flash slot" ) );
    CHECK_THAT( thrown_message( -10, 0 ), ContainsSubstring( "too large for this camera's model slot" ) );
    CHECK_THAT( thrown_message( -15, 2 ), ContainsSubstring( "no custom network" ) );
    CHECK_THAT( thrown_message( -15, 0 ), ContainsSubstring( "no detection model" ) );
    // Busy: an NN stream, a FW update or another writer
    CHECK_THAT( nn::error_message( -41, 0 ),
                ContainsSubstring( "Object Detection" ) && ContainsSubstring( "Custom NN" )
                    && ContainsSubstring( "firmware update" ) );
    // The rest read the same on either slot
    CHECK( thrown_message( -6, 2 ) == thrown_message( -6, 0 ) );
    CHECK( thrown_message( -41, 2 ) == thrown_message( -41, 0 ) );
    CHECK_THAT( thrown_message( -99, 2 ), ContainsSubstring( "device error -99" ) );
}


TEST_CASE( "status layout" )
{
    CHECK( offsetof( nn::status, state ) == 4 );
    CHECK( offsetof( nn::status, progress ) == 6 );
    CHECK( offsetof( nn::status, error ) == 8 );
    CHECK( offsetof( nn::status, upload_seq ) == 12 );
    CHECK( offsetof( nn::status, elapsed_ms ) == 24 );

    CHECK_FALSE( nn::is_busy( nn::upload_state::idle ) );
    CHECK( nn::is_busy( nn::upload_state::receiving ) );
    CHECK( nn::is_busy( nn::upload_state::activating ) );
    CHECK_FALSE( nn::is_busy( nn::upload_state::done ) );
    CHECK_FALSE( nn::is_busy( nn::upload_state::error ) );
}


TEST_CASE( "status reply" )
{
    nn::status sent = {};
    sent.state = nn::upload_state::writing_flash;
    sent.progress = 40;
    sent.upload_seq = 9;
    sent.model_state = 2;  // not used yet: any value parses
    auto const bytes = reinterpret_cast< const uint8_t * >( &sent );
    auto reply = nn::build_table( nn::STATUS_TABLE_ID, bytes, sizeof( sent ) );
    REQUIRE( reply.size() == 44 );

    auto status = nn::parse_status( reply );
    CHECK( status.state == nn::upload_state::writing_flash );
    // The header version is not checked: the other byte order parses too
    auto other_version = reply;
    other_version[0] = 0x01;
    other_version[1] = 0x00;
    CHECK( nn::parse_status( other_version ).upload_seq == 9 );
    CHECK( status.progress == 40 );
    CHECK( status.upload_seq == 9 );
    CHECK( status.model_state == 2 );

    // A longer status (a later version) is accepted
    std::vector< uint8_t > longer( bytes, bytes + sizeof( sent ) );
    longer.resize( sizeof( sent ) + 4 );
    CHECK( nn::parse_status( nn::build_table( nn::STATUS_TABLE_ID, longer.data(), longer.size() ) ).upload_seq == 9 );

    auto parse_error = []( std::vector< uint8_t > const & reply ) -> std::string
    {
        try
        {
            nn::parse_status( reply );
        }
        catch( librealsense_exception const & e )
        {
            return e.what();
        }
        return {};
    };
    
    auto corrupt = reply;
    // Intentionally corrupt the last byte to test error handling
    corrupt.back() ^= 1;
    CHECK_THAT( parse_error( corrupt ), ContainsSubstring( "invalid NN status" ) );
    CHECK_THAT( parse_error( nn::build_table( nn::PACKAGE_TABLE_ID, bytes, sizeof( sent ) ) ),
                ContainsSubstring( "invalid NN status" ) );
    CHECK_THAT( parse_error( nn::build_table( nn::STATUS_TABLE_ID, bytes, sizeof( sent ) - 1 ) ),
                ContainsSubstring( "too short" ) );
    auto truncated = nn::build_table( nn::STATUS_TABLE_ID, longer.data(), longer.size() );
    truncated.pop_back();
    CHECK_THAT( parse_error( truncated ), ContainsSubstring( "invalid NN status" ) );
    // The status alone, without the header, as before FW added it
    CHECK_THAT( parse_error( std::vector< uint8_t >( bytes, bytes + sizeof( sent ) ) ), ContainsSubstring( "too short" ) );
}


// Custom NN frames are parsed in nn/pytest-custom-nn-frames.py, through a software device
TEST_CASE( "custom nn frame layout" )
{
    CHECK( offsetof( nn::custom_nn_frame_header, payload_size ) == 7 );
    CHECK( offsetof( nn::custom_nn_frame_header, model_id ) == 11 );
    CHECK( offsetof( nn::custom_nn_frame_header, generation ) == 15 );
    CHECK( offsetof( nn::custom_nn_frame_header, crc32 ) == 19 );
    CHECK( offsetof( nn::custom_nn_payload_header, frame_id ) == 8 );
    CHECK( offsetof( nn::custom_nn_payload_header, source_frame_id ) == 16 );
    CHECK( offsetof( nn::custom_nn_payload_header, tensor_count ) == 20 );
    CHECK( offsetof( nn::custom_nn_payload_header, status ) == 21 );
    CHECK( offsetof( nn::custom_nn_tensor_header, byte_size ) == 2 );

    CHECK( nn::dtype_size( RS2_NN_DTYPE_S16 ) == 2 );
    CHECK( nn::dtype_size( RS2_NN_DTYPE_U8 ) == 1 );
    CHECK( nn::dtype_size( RS2_NN_DTYPE_F32 ) == 4 );
    CHECK( nn::dtype_size( RS2_NN_DTYPE_COUNT ) == 0 );
}
