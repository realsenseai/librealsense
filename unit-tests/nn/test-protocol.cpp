// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/nn/nn-protocol.cpp
//#cmake:add-file ../../src/nn/nn-loader.cpp
//#cmake:add-file ../../src/nn/nn-info.cpp

#include "../catch.h"
#include <src/nn/nn-protocol.h>
#include <src/nn/nn-loader.h>
#include <src/nn/nn-info.h>
#include <src/librealsense-exception.h>
#include <rsutils/number/crc32.h>
#include <rsutils/json.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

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

    CHECK_THROWS_AS( validate_nn_upload_args( 0, RS2_NN_TARGET_FLASH, 0, true ), invalid_value_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( nn::MAX_FILE_SIZE + 1, RS2_NN_TARGET_FLASH, 0, true ), invalid_value_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_DDR, 0, true ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 1, true ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, -1, true ), not_implemented_exception );
    CHECK_THROWS_AS( validate_nn_upload_args( 1, RS2_NN_TARGET_FLASH, 0, false ), not_implemented_exception );
}


static std::string thrown_message( int32_t code )
{
    try
    {
        nn::throw_error( code );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "error mapping" )
{
    CHECK_THROWS_AS( nn::throw_error( -1 ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -4 ), not_implemented_exception );
    CHECK_THAT( thrown_message( -4 ), ContainsSubstring( "locked" ) );
    CHECK_THROWS_AS( nn::throw_error( -12 ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -19 ), not_implemented_exception );
    CHECK_THROWS_AS( nn::throw_error( -10 ), invalid_value_exception );
    CHECK_THAT( thrown_message( -10 ), ContainsSubstring( "too large for this camera's model slot" ) && ContainsSubstring( "(-10)" ) );
    CHECK_THROWS_AS( nn::throw_error( -34 ), not_implemented_exception );
    CHECK_THAT( thrown_message( -34 ), ContainsSubstring( "locked" ) );
    CHECK_THAT( nn::error_message( -1 ), ContainsSubstring( "invalid command" ) );
    CHECK_THAT( nn::error_message( -5 ), ContainsSubstring( "not valid for this camera" ) && ContainsSubstring( "converted for" ) );
    CHECK_THAT( nn::error_message( -15 ), ContainsSubstring( "no detection model" ) );
    CHECK_THAT( nn::error_message( -19 ), ContainsSubstring( "package is not supported" ) );
    CHECK_THAT( nn::error_message( -21 ), ContainsSubstring( "allocate resources" ) );
    CHECK_THAT( nn::error_message( -41 ), ContainsSubstring( "busy" ) );
    CHECK( nn::error_message( -99 ) == "device error -99" );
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

// A model's metadata as the conversion service writes it (YOLOv8n, outputs listed out of order)
static const std::string YOLO_METADATA = R"({"format": "custom_nn_v1", "model": "CustomNN", "model_id": null,
  "inputs": [{"buffer_size": 248832, "dequant_scale": 1.0, "dtype": "u8", "format": "NHWC", "index": 0, "name": "images",
              "sizes": [288, 288, 3], "strides": [864, 3, 1]}],
  "outputs": [{"buffer_size": 13632, "dequant_scale": 84.66925, "dtype": "s16", "format": "NHWC", "index": 1,
               "name": "boxes", "quant_scale": 0.0118, "sizes": [1701, 1, 4], "strides": [4, 4, 1], "zero_point": 0},
              {"buffer_size": 272192, "dequant_scale": 32767.0, "dtype": "s16", "format": "NHWC", "index": 0,
               "name": "scores", "quant_scale": 3.05e-05, "sizes": [1701, 1, 80], "strides": [80, 80, 1], "zero_point": 0}]})";


// An NN_INFO reply: the block, then the metadata; extra bytes in the block stand for a later version
static std::vector< uint8_t > make_info( const std::string & metadata, bool present = true, size_t extra = 0,
                                         uint32_t generation = 0 )
{
    nn::info block = {};
    block.version = 0x0100;
    block.size = uint16_t( sizeof( block ) + extra );
    block.slot = nn::CUSTOM_SLOT;
    block.present = present;
    block.model_state = present ? 1 : 0;
    block.generation = generation ? generation
                                  : rsutils::number::calc_crc32( (const uint8_t *)metadata.data(), metadata.size() );
    block.frame_size = 289344;
    block.frame_height = 283;
    block.metadata_size = uint32_t( metadata.size() );
    std::vector< uint8_t > payload( (const uint8_t *)&block, (const uint8_t *)&block + sizeof( block ) );
    payload.resize( payload.size() + extra, 0xEE );
    payload.insert( payload.end(), metadata.begin(), metadata.end() );
    return nn::build_table( nn::INFO_TABLE_ID, payload.data(), payload.size() );
}


static std::string info_error( std::vector< uint8_t > const & reply )
{
    try
    {
        nn::parse_info( reply );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "info reply" )
{
    CHECK( offsetof( nn::info, generation ) == 8 );
    CHECK( offsetof( nn::info, metadata_size ) == 20 );

    auto stored = nn::parse_info( make_info( YOLO_METADATA ) );
    CHECK( stored.block.present == 1 );
    CHECK( stored.block.frame_height == 283 );
    CHECK( stored.metadata == YOLO_METADATA );

    // A later, longer block: the metadata follows the block's own size
    CHECK( nn::parse_info( make_info( YOLO_METADATA, true, 8 ) ).metadata == YOLO_METADATA );

    // No model: no metadata, generation 0
    auto none = nn::parse_info( make_info( "", false, 0, 0 ) );
    CHECK( none.block.present == 0 );
    CHECK( none.metadata.empty() );

    CHECK_THAT( info_error( make_info( YOLO_METADATA, true, 0, 0x12345678 ) ), ContainsSubstring( "generation" ) );
    auto status_table = nn::build_table( nn::STATUS_TABLE_ID, make_info( "" ).data() + 16, 24 );
    CHECK_THAT( info_error( status_table ), ContainsSubstring( "invalid NN info table" ) );

    // A metadata size past the table
    auto reply = make_info( YOLO_METADATA );
    reply.resize( reply.size() - 10 );
    auto shorter = nn::build_table( nn::INFO_TABLE_ID, reply.data() + 16, reply.size() - 16 );
    CHECK_THAT( info_error( shorter ), ContainsSubstring( "bytes of metadata" ) );
}


static std::string description_error( const std::string & metadata )
{
    try
    {
        nn::parse_model_description( metadata, 1 );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}


TEST_CASE( "model description" )
{
    auto desc = nn::parse_model_description( YOLO_METADATA, 0x2472D988 );
    CHECK( desc->generation == 0x2472D988 );
    CHECK( desc->model == "CustomNN" );
    REQUIRE( desc->outputs.size() == 2 );
    // Placed by index, as the frame's tensors carry it
    auto const & scores = desc->outputs[0];
    CHECK( scores.name == "scores" );
    CHECK( scores.dtype == RS2_NN_DTYPE_S16 );
    CHECK( scores.sizes == std::vector< int >{ 1701, 1, 80 } );
    CHECK( scores.format == "NHWC" );
    CHECK( scores.strides == std::vector< int >{ 80, 80, 1 } );
    CHECK( scores.buffer_size == 272192 );
    CHECK( scores.dequant_scale == 32767.f );
    CHECK( desc->outputs[1].name == "boxes" );

    auto with = [&]( const std::string & from, const std::string & to )
    {
        auto md = YOLO_METADATA;
        md.replace( md.find( from ), from.size(), to );
        return md;
    };
    CHECK_THAT( description_error( with( "custom_nn_v1", "custom_nn_v9" ) ), ContainsSubstring( "unsupported format" ) );
    CHECK_THAT( description_error( with( "\"index\": 1", "\"index\": 0" ) ), ContainsSubstring( "output index 0" ) );
    CHECK_THAT( description_error( with( "\"dtype\": \"s16\"", "\"dtype\": \"bf16\"" ) ), ContainsSubstring( "bf16" ) );
    CHECK_THAT( description_error( with( "\"name\": \"boxes\", ", "" ) ), ContainsSubstring( "name" ) );
    CHECK_THAT( description_error( "not json" ), ContainsSubstring( "Invalid Custom NN model metadata" ) );

    // Strides: dense (a size-1 dimension's stride is never used), padded, or not given
    CHECK( scores.dense );
    CHECK( desc->outputs[1].dense );
    CHECK( nn::parse_model_description( with( "\"strides\": [80, 80, 1]", "\"strides\": [80, 7, 1]" ), 0 )->outputs[0].dense );
    CHECK_FALSE( nn::parse_model_description( with( "\"strides\": [80, 80, 1]", "\"strides\": [96, 96, 1]" ), 0 )->outputs[0].dense );
    CHECK_FALSE( nn::parse_model_description( with( "\"strides\": [80, 80, 1]", "\"strides\": [80, 1]" ), 0 )->outputs[0].dense );
    CHECK( nn::parse_model_description( with( ", \"strides\": [80, 80, 1]", "" ), 0 )->outputs[0].dense );

    // No output index, as in older packages (c6): the outputs are in listed order
    auto no_index = YOLO_METADATA;
    std::string const index_key = "\"index\": 0, ";
    for( auto pos = no_index.find( "\"index\"", no_index.find( "outputs" ) ); pos != std::string::npos;
         pos = no_index.find( "\"index\"", pos ) )
        no_index.erase( pos, index_key.size() );
    auto const listed = nn::parse_model_description( no_index, 0 );
    CHECK( listed->outputs[0].name == "boxes" );
    CHECK( listed->outputs[1].name == "scores" );

    // Model id: 0 unless a whole number that fits 32 bits
    auto model_id = [&]( const std::string & value )
    { return nn::parse_model_description( with( "\"model_id\": null", "\"model_id\": " + value ), 0 )->model_id; };
    CHECK( desc->model_id == 0 );
    CHECK( model_id( "305441741" ) == 0x1234ABCD );
    CHECK( model_id( "4294967295" ) == 0xFFFFFFFF );
    CHECK( model_id( "42.0" ) == 42 );
    CHECK( model_id( "42.5" ) == 0 );
    CHECK( model_id( "4294967296" ) == 0 );
    CHECK( model_id( "-1" ) == 0 );
    CHECK( model_id( "\"7\"" ) == 0 );
    CHECK( nn::parse_model_description( with( "\"model_id\": null,", "" ), 0 )->model_id == 0 );
}


TEST_CASE( "model info json" )
{
    auto j = rsutils::json::parse( nn::to_json( nn::parse_info( make_info( YOLO_METADATA ) ) ) );
    CHECK( j["present"] == true );
    CHECK( j["frame_height"] == 283 );
    CHECK( j["metadata"]["outputs"].size() == 2 );
    CHECK( j["model_id"] == 0 );
    auto md = YOLO_METADATA;
    md.replace( md.find( "null" ), 4, "42" );
    CHECK( rsutils::json::parse( nn::to_json( nn::parse_info( make_info( md ) ) ) )["model_id"] == 42 );

    auto none = rsutils::json::parse( nn::to_json( nn::parse_info( make_info( "", false, 0, 0 ) ) ) );
    CHECK( none["present"] == false );
    CHECK_FALSE( none.contains( "metadata" ) );
}


// Custom NN frames: the stream's frame layout, parsed by nn-protocol

static size_t round64( size_t n ) { return ( n + 63 ) / 64 * 64; }

// A version 3 frame as the D585 sends it: every part on a 64-byte boundary, padded to 1024 x H
static std::vector< uint8_t > make_frame( std::vector< std::vector< uint8_t > > const & tensors,
                                          uint8_t status = 0,
                                          uint32_t generation = 0x2472D988,
                                          uint8_t dtype = RS2_NN_DTYPE_U8,
                                          uint32_t model_id = 0x1234ABCD )
{
    size_t end = 64;
    for( auto const & t : tensors )
        end += 64 + round64( t.size() );
    std::vector< uint8_t > frame( ( end + 1023 ) / 1024 * 1024 );

    nn::custom_nn_payload_header payload{ 1234.5, 77, 76, uint8_t( tensors.size() ), status };
    size_t offset = 64;
    for( size_t i = 0; i < tensors.size(); ++i )
    {
        nn::custom_nn_tensor_header th{ uint8_t( i ), dtype, uint32_t( tensors[i].size() ) };
        std::memcpy( frame.data() + offset, &th, sizeof( th ) );
        std::memcpy( frame.data() + offset + 64, tensors[i].data(), tensors[i].size() );
        offset += 64 + round64( tensors[i].size() );
    }
    std::memcpy( frame.data() + sizeof( nn::custom_nn_frame_header ), &payload, sizeof( payload ) );

    uint32_t const payload_size = uint32_t( end - sizeof( nn::custom_nn_frame_header ) );
    nn::custom_nn_frame_header header{ nn::CUSTOM_NN_MAGIC, nn::CUSTOM_NN_VERSION, uint8_t( status ? nn::CUSTOM_NN_ERROR_FLAG : 0 ),
                                       payload_size, model_id, generation,
                                       rsutils::number::calc_crc32( frame.data() + sizeof( header ), payload_size ) };
    std::memcpy( frame.data(), &header, sizeof( header ) );
    return frame;
}

// A version 1 frame, as the D555E test FW sends it: every part packed right after the one before, padded to 1024 x H
static std::vector< uint8_t > make_frame_v1( std::vector< std::vector< uint8_t > > const & tensors )
{
    std::vector< uint8_t > body;
    nn::custom_nn_payload_header payload{ 1234.5, 77, 76, uint8_t( tensors.size() ), 0 };
    body.insert( body.end(), (const uint8_t *)&payload, (const uint8_t *)&payload + sizeof( payload ) );
    for( size_t i = 0; i < tensors.size(); ++i )
    {
        nn::custom_nn_tensor_header th{ uint8_t( i ), RS2_NN_DTYPE_U8, uint32_t( tensors[i].size() ) };
        body.insert( body.end(), (const uint8_t *)&th, (const uint8_t *)&th + sizeof( th ) );
        body.insert( body.end(), tensors[i].begin(), tensors[i].end() );
    }
    nn::custom_nn_frame_header_v1 header{ nn::CUSTOM_NN_MAGIC, nn::CUSTOM_NN_VERSION_PACKED, 0, uint32_t( body.size() ),
                                          0x2472D988, rsutils::number::calc_crc32( body.data(), body.size() ) };
    std::vector< uint8_t > frame( (const uint8_t *)&header, (const uint8_t *)&header + sizeof( header ) );
    frame.insert( frame.end(), body.begin(), body.end() );
    frame.resize( ( frame.size() + 1023 ) / 1024 * 1024 );
    return frame;
}

static std::vector< uint8_t > bytes( size_t n, uint8_t first = 1 )
{
    std::vector< uint8_t > v( n );
    for( size_t i = 0; i < n; ++i )
        v[i] = uint8_t( first + i );
    return v;
}

static nn::custom_nn_frame_layout parse( std::vector< uint8_t > const & frame )
{
    return nn::parse_custom_nn_frame( frame.data(), frame.size() );
}

// The parse error, or empty when the frame parses
static std::string error_of( std::vector< uint8_t > const & frame, size_t size = 0 )
{
    try
    {
        nn::parse_custom_nn_frame( frame.data(), size ? size : frame.size() );
    }
    catch( librealsense_exception const & e )
    {
        return e.what();
    }
    return {};
}

// Rewrites the CRC after a change to the payload, so only the change itself is tested
static void fix_crc( std::vector< uint8_t > & frame )
{
    nn::custom_nn_frame_header header;
    std::memcpy( &header, frame.data(), sizeof( header ) );
    header.crc32 = rsutils::number::calc_crc32( frame.data() + sizeof( header ), header.payload_size );
    std::memcpy( frame.data(), &header, sizeof( header ) );
}


TEST_CASE( "custom nn frame layout" )
{
    CHECK( offsetof( nn::custom_nn_frame_header, payload_size ) == 7 );
    CHECK( offsetof( nn::custom_nn_frame_header, model_id ) == 11 );
    CHECK( offsetof( nn::custom_nn_frame_header, generation ) == 15 );
    CHECK( offsetof( nn::custom_nn_frame_header, crc32 ) == 19 );
    CHECK( offsetof( nn::custom_nn_frame_header_v1, generation ) == 11 );
    CHECK( offsetof( nn::custom_nn_frame_header_v1, crc32 ) == 15 );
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


TEST_CASE( "custom nn frame tensors" )
{
    // Sizes around each 64-byte boundary, and six outputs as DAMO-YOLO
    std::vector< std::vector< uint8_t > > tensors = { bytes( 1 ), bytes( 63, 10 ), bytes( 64, 20 ),
                                                      bytes( 65, 30 ), bytes( 128, 40 ), bytes( 338, 50 ) };
    auto frame = make_frame( tensors );
    REQUIRE( frame.size() == 2048 );

    auto layout = parse( frame );
    CHECK( layout.header.model_id == 0x1234ABCD );
    CHECK( layout.header.generation == 0x2472D988 );
    CHECK( layout.payload.timestamp_ms == 1234.5 );
    CHECK( layout.payload.frame_id == 77 );
    CHECK( layout.payload.source_frame_id == 76 );
    CHECK( layout.payload.status == 0 );
    REQUIRE( layout.tensors.size() == tensors.size() );

    size_t offset = 128;
    for( size_t i = 0; i < tensors.size(); ++i )
    {
        auto const & t = layout.tensors[i];
        CHECK( t.output_index == i );
        CHECK( t.dtype == RS2_NN_DTYPE_U8 );
        CHECK( t.offset == offset );
        CHECK( t.size == tensors[i].size() );
        CHECK( std::memcmp( frame.data() + t.offset, tensors[i].data(), t.size ) == 0 );
        offset += round64( t.size ) + 64;
    }

    // A package without a model id
    CHECK( parse( make_frame( tensors, 0, 1, RS2_NN_DTYPE_U8, 0 ) ).header.model_id == 0 );
}


TEST_CASE( "custom nn version 1 frames" )
{
    std::vector< std::vector< uint8_t > > tensors = { bytes( 1 ), bytes( 63, 10 ), bytes( 338, 50 ) };
    auto frame = make_frame_v1( tensors );
    auto layout = parse( frame );
    CHECK( layout.header.version == nn::CUSTOM_NN_VERSION_PACKED );
    CHECK( layout.header.model_id == 0 );
    CHECK( layout.header.generation == 0x2472D988 );
    CHECK( layout.payload.frame_id == 77 );
    REQUIRE( layout.tensors.size() == tensors.size() );
    size_t offset = 19 + 22;
    for( size_t i = 0; i < tensors.size(); ++i )
    {
        offset += 6;
        CHECK( layout.tensors[i].offset == offset );
        CHECK( std::memcmp( frame.data() + offset, tensors[i].data(), tensors[i].size() ) == 0 );
        offset += tensors[i].size();
    }

    // Measured on a D555E: MobileNetV2's 2,048 B output makes a 2,095 B frame
    auto const mobilenet = parse( make_frame_v1( { bytes( 2048 ) } ) ).tensors.at( 0 );
    CHECK( mobilenet.offset + mobilenet.size == 2095 );
}


TEST_CASE( "custom nn frame at the size cap" )
{
    // 1024 x 3072: one s16 tensor filling it
    auto frame = make_frame( { bytes( 1024 * 3072 - 128 ) }, 0, 1, RS2_NN_DTYPE_S16 );
    REQUIRE( frame.size() == 1024 * 3072 );
    auto layout = parse( frame );
    REQUIRE( layout.tensors.size() == 1 );
    CHECK( layout.tensors[0].dtype == RS2_NN_DTYPE_S16 );
    CHECK( layout.tensors[0].size == 1024 * 3072 - 128 );
}


TEST_CASE( "custom nn error frames" )
{
    // 64 bytes, the error flag, no tensors, as the FW's writer makes them
    for( uint8_t status = 1; status <= 6; ++status )
    {
        CAPTURE( status );
        auto const error = parse( make_frame( {}, status ) );
        CHECK( error.payload.status == status );
        CHECK( error.header.flags == nn::CUSTOM_NN_ERROR_FLAG );
        CHECK( error.header.payload_size == 41 );
        CHECK( error.tensors.empty() );
    }
    CHECK_THAT( nn::custom_nn_status_message( 4, 0 ), ContainsSubstring( "reset the camera" ) );
    CHECK_THAT( nn::custom_nn_status_message( 4, 0x56ECB061 ), ContainsSubstring( "Upload it again" ) );
    CHECK_THAT( nn::custom_nn_status_message( 5, 1 ), ContainsSubstring( "Inference failed" ) );
    CHECK_THAT( nn::custom_nn_status_message( 6, 1 ), ContainsSubstring( "stopped the camera's DSP" ) && ContainsSubstring( "Reset the camera" ) );
    CHECK( std::string( nn::custom_nn_status_message( 0, 1 ) ).empty() );
    CHECK_THAT( nn::custom_nn_status_message( 1, 1 ), ContainsSubstring( "no Custom NN model description" ) );
    CHECK_THAT( nn::custom_nn_status_message( 2, 1 ), ContainsSubstring( "didn't fit" ) );
    CHECK_THAT( nn::custom_nn_status_message( 3, 1 ), ContainsSubstring( "invalid" ) );
    CHECK_THAT( nn::custom_nn_status_message( 9, 1 ), ContainsSubstring( "couldn't run" ) );

    // An error frame's tensors are never read, whatever its count says
    auto frame = make_frame( { bytes( 64 ) }, 5 );
    CHECK( parse( frame ).tensors.empty() );
}


TEST_CASE( "custom nn invalid frames" )
{
    auto const good = make_frame( { bytes( 100 ), bytes( 6 ) } );
    REQUIRE( error_of( good ).empty() );

    auto frame = good;
    frame[0] ^= 1;
    CHECK_THAT( error_of( frame ), ContainsSubstring( "magic" ) );

    // Version 2, sent only by earlier D585 test images, is refused
    frame = good;
    frame[5] = 0x02;
    CHECK_THAT( error_of( frame ), ContainsSubstring( "unsupported version 0x200" ) );

    frame = good;
    frame[200] ^= 0xFF;
    CHECK_THAT( error_of( frame ), ContainsSubstring( "CRC" ) );

    CHECK_THAT( error_of( good, 63 ), ContainsSubstring( "63 bytes" ) );
    // payload_size counts bytes past the end of the buffer
    CHECK_THAT( error_of( good, 256 ), ContainsSubstring( "payload size" ) );

    // A tensor larger than the payload
    frame = good;
    frame[64 + 2] = 0xFF;
    frame[64 + 3] = 0xFF;
    fix_crc( frame );
    CHECK_THAT( error_of( frame ), ContainsSubstring( "past the payload" ) );

    // More tensors than the payload holds
    frame = good;
    frame[23 + 20] = 3;
    fix_crc( frame );
    CHECK_THAT( error_of( frame ), ContainsSubstring( "tensor 2 header" ) );

    // Unknown dtype
    frame = good;
    frame[64 + 1] = RS2_NN_DTYPE_COUNT;
    fix_crc( frame );
    CHECK_THAT( error_of( frame ), ContainsSubstring( "dtype" ) );

    // An s16 tensor of an odd number of bytes
    frame = make_frame( { bytes( 5 ) }, 0, 1, RS2_NN_DTYPE_S16 );
    CHECK_THAT( error_of( frame ), ContainsSubstring( "dtype" ) );
}



// Frames CMake downloads from the test data (see custom-nn-frames.md, next to this file)
static std::vector< uint8_t > frame_file( std::string const & name )
{
    std::string const path = UNIT_TESTS_DATA_DIR "/nn/" + name;
    std::ifstream file( path, std::ios::binary );
    if( ! file )
        FAIL( path << " is missing: CMake downloads it (see custom-nn-frames.md)" );
    return std::vector< uint8_t >( std::istreambuf_iterator< char >( file ), {} );
}

// Byte k of output i's data is ( i * 37 + k ) mod 256
static bool has_pattern( std::vector< uint8_t > const & frame, nn::custom_nn_tensor const & t )
{
    for( size_t k = 0; k < t.size; ++k )
        if( frame[t.offset + k] != uint8_t( t.output_index * 37 + k ) )
            return false;
    return true;
}


TEST_CASE( "custom nn host-built frames" )
{
    auto const frame = frame_file( "v3_01_ok_model_id_42_1024x313.bin" );
    REQUIRE( frame.size() == 1024 * 313 );
    auto layout = parse( frame );
    CHECK( layout.header.version == nn::CUSTOM_NN_VERSION );
    CHECK( layout.header.flags == 0 );
    CHECK( 23 + layout.header.payload_size == 320064 );
    CHECK( layout.header.model_id == 42 );
    CHECK( layout.header.generation == 0x1234ABCD );
    CHECK( layout.payload.timestamp_ms == 123456.789 );
    CHECK( layout.payload.source_frame_id == 136 + layout.payload.frame_id );
    // The host writer pads each size to 64 bytes; a camera writes the real size (see the recorded frame below)
    std::vector< size_t > const offsets = { 128, 15104, 15552, 75136, 76608, 314624 };
    REQUIRE( layout.tensors.size() == 6 );
    for( size_t i = 0; i < 6; ++i )
    {
        auto const & t = layout.tensors[i];
        CHECK( t.output_index == i );
        CHECK( t.dtype == RS2_NN_DTYPE_S16 );
        CHECK( t.offset == offsets[i] );
        CHECK( has_pattern( frame, t ) );
    }

    // model_id sits in the header, outside the CRC
    for( uint32_t const id : { 0u, 0xFFFFFFFFu } )
    {
        auto with_id = frame;
        std::memcpy( &with_id[offsetof( nn::custom_nn_frame_header, model_id )], &id, sizeof( id ) );
        CHECK( parse( with_id ).header.model_id == id );
    }

    // Tensors in DSP order, their data not a multiple of 64 bytes
    auto const small_frame = frame_file( "v3_04_ok_small_unaligned_1024x1.bin" );
    layout = parse( small_frame );
    CHECK( layout.header.model_id == 7 );
    CHECK( 23 + layout.header.payload_size == 576 );
    REQUIRE( layout.tensors.size() == 3 );
    std::vector< std::vector< size_t > > const small_tensors = { { 2, 128, 6 }, { 0, 256, 130 }, { 1, 512, 64 } };
    for( size_t i = 0; i < 3; ++i )
    {
        auto const & t = layout.tensors[i];
        CHECK( t.output_index == small_tensors[i][0] );
        CHECK( t.offset == small_tensors[i][1] );
        CHECK( t.size == small_tensors[i][2] );
        CHECK( has_pattern( small_frame, t ) );
    }

    // File 01 with one byte changed: a bad CRC, a frame that would end past the wire frame, an unknown version
    auto bad = frame;
    bad[128] ^= 1;
    CHECK_THAT( error_of( bad ), ContainsSubstring( "CRC" ) );
    bad = frame;
    uint32_t const wire_size = 1024 * 313;
    std::memcpy( &bad[7], &wire_size, sizeof( wire_size ) );
    CHECK_THAT( error_of( bad ), ContainsSubstring( "payload size" ) );
    bad = frame;
    bad[5] = 0x04;
    CHECK_THAT( error_of( bad ), ContainsSubstring( "unsupported version 0x400" ) );
}


TEST_CASE( "custom nn frame recorded on a D585" )
{
    // DAMO-YOLO in slot 2, the second frame of a stream; a package without model_id gives 0
    auto const frame = frame_file( "d585_damo_yolo_1024x313.bin" );
    REQUIRE( frame.size() == 1024 * 313 );
    auto const layout = parse( frame );
    CHECK( layout.header.version == nn::CUSTOM_NN_VERSION );
    CHECK( layout.header.flags == 0 );
    CHECK( 23 + layout.header.payload_size == 320064 );
    CHECK( layout.header.model_id == 0 );
    CHECK( layout.header.generation == 0xD3B4048D );
    CHECK( layout.payload.status == 0 );
    CHECK( layout.payload.frame_id == 1 );
    CHECK( layout.payload.source_frame_id == 6 );
    // Each size is the tensor's element count x 2, the data padded with zeros to the next 64 bytes
    std::vector< size_t > const offsets = { 128, 15104, 15552, 75136, 76608, 314624 };
    std::vector< uint32_t > const sizes = { 14872, 338, 59488, 1352, 237952, 5408 };
    REQUIRE( layout.tensors.size() == 6 );
    for( size_t i = 0; i < 6; ++i )
    {
        auto const & t = layout.tensors[i];
        CHECK( t.output_index == i );
        CHECK( t.dtype == RS2_NN_DTYPE_S16 );
        CHECK( t.offset == offsets[i] );
        CHECK( t.size == sizes[i] );
        CHECK( std::all_of( frame.begin() + t.offset + t.size, frame.begin() + round64( t.offset + t.size ), []( uint8_t b ) { return b == 0; } ) );
    }
}
