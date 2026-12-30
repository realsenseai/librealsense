// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "nn-protocol.h"

#include <src/librealsense-exception.h>
#include <src/ds/d500/d500-types/common.h>

#include <rsutils/number/crc32.h>
#include <rsutils/string/from.h>

#include <cstring>

namespace librealsense {
namespace nn {

static_assert( sizeof( table_header ) == TABLE_HEADER_SIZE, "unexpected table header size" );


std::vector< uint8_t > build_table( uint16_t table_id, const uint8_t * file, size_t size )
{
    table_header header( TABLE_VERSION, table_id, static_cast< uint32_t >( size ), 0, rsutils::number::calc_crc32( file, size ) );
    std::vector< uint8_t > table( sizeof( header ) + size );
    std::memcpy( table.data(), &header, sizeof( header ) );
    std::memcpy( table.data() + sizeof( header ), file, size );
    return table;
}

size_t table_size( const std::vector< uint8_t > & first_chunk )
{
    return first_chunk.size() < TABLE_HEADER_SIZE
             ? 0 : TABLE_HEADER_SIZE + reinterpret_cast< const table_header * >( first_chunk.data() )->get_table_size();
}


static uint32_t check_table( const std::vector< uint8_t > & reply, uint16_t table_id, size_t min_size, const char * what )
{
    if( reply.size() < TABLE_HEADER_SIZE + min_size )
    {
        throw invalid_value_exception( rsutils::string::from() << what << " table too short: " << reply.size() << " bytes" );
    }

    auto header = reinterpret_cast< const table_header * >( reply.data() );
    auto const data = reply.data() + TABLE_HEADER_SIZE;
    auto table_size = header->get_table_size();

    if( header->get_table_type() != table_id
        || table_size < min_size
        || table_size > reply.size() - TABLE_HEADER_SIZE
        || header->get_crc32() != rsutils::number::calc_crc32( data, table_size ) )
    {
        throw invalid_value_exception( rsutils::string::from() << "invalid " << what << " table" );
    }
    return table_size;
}


status parse_status( const std::vector< uint8_t > & reply )
{
    status result;
    check_table( reply, STATUS_TABLE_ID, sizeof( result ), "NN status" );
    std::memcpy( &result, reply.data() + TABLE_HEADER_SIZE, sizeof( result ) );
    return result;
}


stored_model parse_info( const std::vector< uint8_t > & reply )
{
    stored_model result;
    auto const table_size = check_table( reply, INFO_TABLE_ID, sizeof( result.block ), "NN info" );
    auto const data = reply.data() + TABLE_HEADER_SIZE;
    std::memcpy( &result.block, data, sizeof( result.block ) );
    auto const & block = result.block;
    // The block may grow in later versions: the metadata follows its own size
    if( block.size < sizeof( block ) || size_t( block.size ) + block.metadata_size > table_size )
        throw invalid_value_exception( rsutils::string::from() << "invalid NN info: block " << block.size << " bytes and "
                                                               << block.metadata_size << " bytes of metadata in "
                                                               << table_size );
    auto const metadata = data + block.size;
    if( block.present && rsutils::number::calc_crc32( metadata, block.metadata_size ) != block.generation )
        throw invalid_value_exception( "invalid NN info: the metadata doesn't match the model generation" );
    result.metadata.assign( reinterpret_cast< const char * >( metadata ), block.metadata_size );
    return result;
}


// Slot 2 (a custom network) has more causes behind -5, -10 and -15 than slot 0
static const char * custom_slot_message( int32_t code )
{
    switch( code )
    {
    case -5:
        return "the package is not a valid custom network for this camera. Check that it holds the network library as "
               "well as the weights, unzipped, that it was converted for this camera's firmware, that its input is at "
               "most 416 x 416, and that every output is s16, has dense strides (no gaps, no zero stride) and fits its "
               "buffer";
    case -10:
        return "the custom network exceeds this camera's limits: an output frame over 3 MiB, scratch memory over its "
               "budget, or a part larger than its flash slot";
    case -15:
        return "writing the custom network to the camera failed. The camera has no custom network until an upload "
               "succeeds; upload again";
    default: return nullptr;
    }
}


std::string error_message( int32_t code, int slot )
{
    if( slot == CUSTOM_SLOT )
        if( auto const msg = custom_slot_message( code ) )
            return msg;
    switch( code )
    {
    case -1: return "invalid command";
    case -2: return "invalid upload parameter";
    case -3: return "a model in the device file system overrides the flash slot; remove it before uploading";
    case -4:
    case -34:
        return "the camera refused the upload as unauthorized; if the camera is locked, its firmware may not support "
               "signed NN packages; update it";
    case -5:
        return "the model file is not valid for this camera. Check that it was converted for this camera's firmware "
               "version";
    case -6: return "package CRC mismatch";
    case -10: return "the model is too large for this camera's model slot; the limit depends on the camera firmware";
    case -12: return "NN upload is not supported by this firmware";
    case -15:
        return "writing the model to the camera failed. The camera has no detection model until an upload succeeds; "
               "upload again";
    case -19:
        return "this model package is not supported by this camera's firmware (its format, codec, signature or model "
               "type)";
    case -20: return "incomplete transfer";
    case -21: return "the camera could not allocate resources for the upload; reset the camera and try again";
    case -41:
        return "the camera is busy: stop Object Detection and Custom NN streaming and wait for any firmware update or "
               "other upload to finish, then try again";
    case -65:
        return "this model package is not signed. NN model packages must be signed with the camera's key in the "
               "Perception Service";
    case -66: return "the model package's signature does not verify. Sign it again with the Perception Service";
    case -67:
        return "the model package is signed with a key this camera does not hold. Sign it with this camera's key (release "
               "or debug) in the Perception Service";
    default: return rsutils::string::from() << "device error " << code;
    }
}


void throw_error( int32_t code, int slot, bool model_unchanged )
{
    std::string msg = rsutils::string::from()
                   << ( code == -1 && slot == CUSTOM_SLOT ? "Custom NN upload is not supported by this camera's firmware"
                                                          : "NN upload failed: " + error_message( code, slot ) )
                   << " (" << code << ")" << ( model_unchanged ? ". The model on the camera is unchanged" : "" );
    if( is_unsupported_firmware( code ) || code == -4 || code == -34 )
        throw not_implemented_exception( msg );
    throw invalid_value_exception( msg );
}


size_t dtype_size( rs2_nn_dtype dtype )
{
    switch( dtype )
    {
    case RS2_NN_DTYPE_S8:
    case RS2_NN_DTYPE_U8: return 1;
    case RS2_NN_DTYPE_S16:
    case RS2_NN_DTYPE_U16: return 2;
    case RS2_NN_DTYPE_F32: return 4;
    default: return 0;
    }
}


static size_t round_up( size_t size, size_t alignment ) { return ( size + alignment - 1 ) / alignment * alignment; }


custom_nn_frame_layout parse_custom_nn_frame( const uint8_t * data, size_t size )
{
    auto fail = []( std::string const & why ) { throw invalid_value_exception( "Invalid Custom NN frame: " + why ); };
    if( size < CUSTOM_NN_ALIGNMENT )
        fail( rsutils::string::from() << size << " bytes" );

    custom_nn_frame_layout layout;
    auto & header = layout.header;
    std::memcpy( &header, data, sizeof( header ) );
    if( header.magic != CUSTOM_NN_MAGIC )
        fail( rsutils::string::from() << "magic 0x" << std::hex << header.magic );
    if( header.version != CUSTOM_NN_VERSION )
        fail( rsutils::string::from() << "unsupported version 0x" << std::hex << header.version );
    // Both headers are in the first 64 bytes
    std::memcpy( &layout.payload, data + sizeof( header ), sizeof( layout.payload ) );

    size_t const end = sizeof( header ) + size_t( header.payload_size );
    if( end < CUSTOM_NN_ALIGNMENT || end > size )
        fail( rsutils::string::from() << "payload size " << header.payload_size << " in a frame of " << size << " bytes" );
    auto const crc = rsutils::number::calc_crc32( data + sizeof( header ), header.payload_size );
    if( crc != header.crc32 )
        fail( rsutils::string::from() << "CRC 0x" << std::hex << crc << ", expected 0x" << header.crc32 );

    if( ( header.flags & CUSTOM_NN_ERROR_FLAG ) || layout.payload.status != RS2_NN_STATUS_OK )
        return layout;

    size_t offset = CUSTOM_NN_ALIGNMENT;
    for( int i = 0; i < layout.payload.tensor_count; ++i )
    {
        if( offset + CUSTOM_NN_ALIGNMENT > end )
            fail( rsutils::string::from() << "tensor " << i << " header past the payload" );
        custom_nn_tensor_header th;
        std::memcpy( &th, data + offset, sizeof( th ) );
        custom_nn_tensor t{ th.output_index, rs2_nn_dtype( th.dtype ), offset + CUSTOM_NN_ALIGNMENT, th.byte_size };
        size_t const element = th.dtype < RS2_NN_DTYPE_COUNT ? dtype_size( t.dtype ) : 0;
        if( ! element || t.size % element )
            fail( rsutils::string::from() << "tensor " << i << " dtype " << int( th.dtype ) << " with " << t.size << " bytes" );
        if( t.offset + t.size > end )
            fail( rsutils::string::from() << "tensor " << i << " of " << t.size << " bytes past the payload" );
        layout.tensors.push_back( t );
        offset = t.offset + round_up( t.size, CUSTOM_NN_ALIGNMENT );
    }
    return layout;
}


const char * custom_nn_status_message( uint8_t status, uint32_t generation )
{
    switch( rs2_nn_status( status ) )
    {
    case RS2_NN_STATUS_OK: return "";
    case RS2_NN_STATUS_LOAD_FAILED:
        return generation ? "The Custom NN model didn't load. Upload it again."
                          : "A new Custom NN model is installed; reset the camera to use it.";
    case RS2_NN_STATUS_INFERENCE_FAILED: return "Inference failed on this frame.";
    case RS2_NN_STATUS_DSP_FAULT:
        return "The Custom NN model stopped the camera's DSP. Reset the camera. "
               "Object Detection and other perception streams may not work until then.";
    case RS2_NN_STATUS_NO_DESCRIPTION: return "The camera has no Custom NN model description.";
    case RS2_NN_STATUS_TOO_LARGE: return "The Custom NN output didn't fit the frame.";
    case RS2_NN_STATUS_TENSOR_INVALID: return "The Custom NN output was invalid.";
    default: return "The camera couldn't run the Custom NN model on this frame.";
    }
}

}  // namespace nn
}  // namespace librealsense
