// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "nn-info.h"

#include <src/librealsense-exception.h>
#include <src/core/enum-helpers.h>

#include <rsutils/json.h>
#include <rsutils/string/from.h>
#include <rsutils/string/nocase.h>

#include <cmath>

namespace librealsense {
namespace nn {


static rs2_nn_dtype parse_dtype( const std::string & dtype )
{
    for( int i = 0; i < RS2_NN_DTYPE_COUNT; ++i )
        if( rsutils::string::nocase_equal( dtype, get_string( rs2_nn_dtype( i ) ) ) )
            return rs2_nn_dtype( i );
    throw invalid_value_exception( "unknown Custom NN output dtype '" + dtype + "'" );
}


// Strides in elements, the last one varying fastest; none given means dense. A size-1 dimension's stride is never used.
static bool is_dense( const std::vector< int > & sizes, const std::vector< int > & strides )
{
    if( strides.empty() )
        return true;
    if( strides.size() != sizes.size() )
        return false;
    int expected = 1;
    for( size_t i = sizes.size(); i-- > 0; )
    {
        if( sizes[i] != 1 && strides[i] != expected )
            return false;
        expected *= sizes[i];
    }
    return true;
}


static uint32_t parse_model_id( const rsutils::json & metadata )
{
    // As the camera reads it: a whole number in range, 42.0 included
    auto const id = metadata.find( "model_id" );
    if( id == metadata.end() || ! id->is_number() )
        return 0;
    double const value = id->get< double >();
    return value >= 0 && value <= UINT32_MAX && value == std::floor( value ) ? uint32_t( value ) : 0;
}


std::shared_ptr< const model_description > parse_model_description( const std::string & metadata, uint32_t generation )
{
    try
    {
        auto j = rsutils::json::parse( metadata );
        if( j.at( "format" ).get< std::string >() != "custom_nn_v1" )
            throw invalid_value_exception( "unsupported format " + j.at( "format" ).dump() );

        auto desc = std::make_shared< model_description >();
        desc->generation = generation;
        desc->model = j.value( "model", "" );
        desc->model_id = parse_model_id( j );
        auto const & outputs = j.at( "outputs" );
        desc->outputs.resize( outputs.size() );
        std::vector< bool > seen( outputs.size() );
        for( size_t n = 0; n < outputs.size(); ++n )
        {
            auto const & o = outputs[n];
            size_t const index = o.value( "index", n );  // older packages list the outputs in order, with no index
            if( index >= outputs.size() || seen[index] )
                throw invalid_value_exception( rsutils::string::from() << "output index " << index );
            seen[index] = true;
            auto & out = desc->outputs[index];
            out = { o.at( "name" ).get< std::string >(),
                    parse_dtype( o.at( "dtype" ).get< std::string >() ),
                    o.at( "sizes" ).get< std::vector< int > >(),
                    o.value( "format", "" ),
                    o.value( "strides", std::vector< int >() ),
                    o.at( "buffer_size" ).get< uint32_t >(),
                    o.at( "dequant_scale" ).get< float >() };
            out.dense = is_dense( out.sizes, out.strides );
        }
        return desc;
    }
    catch( std::exception const & e )
    {
        throw invalid_value_exception( std::string( "Invalid Custom NN model metadata: " ) + e.what() );
    }
}


tensor_descriptions describe_tensors( const custom_nn_frame_layout & frame, const model_description * description )
{
    tensor_descriptions d;
    // Generation 0 is a frame with no model loaded, as after an install before the reset
    bool const same_model = description && frame.header.generation && description->generation == frame.header.generation;
    for( auto const & t : frame.tensors )
    {
        auto out = same_model && t.output_index < description->outputs.size() ? &description->outputs[t.output_index] : nullptr;
        size_t const elements = t.size / dtype_size( t.dtype );
        size_t described = 1;
        if( out )
            for( int size : out->sizes )
                described *= size_t( size );
        if( out && ( ! out->dense || out->dtype != t.dtype || described != elements ) )
            out = nullptr;
        d.mismatch |= ! out;
        d.outputs.push_back( out );
        d.shapes.push_back( out ? out->sizes : std::vector< int >{ int( elements ) } );
    }
    return d;
}


std::string to_json( const stored_model & stored )
{
    auto const & b = stored.block;
    rsutils::json j = { { "present", b.present != 0 },
                        { "generation", b.generation },
                        { "frame_size", b.frame_size },
                        { "frame_height", b.frame_height } };
    if( b.present )
    {
        auto metadata = rsutils::json::parse( stored.metadata, nullptr, false );
        j["metadata"] = metadata.is_discarded() ? rsutils::json( stored.metadata ) : metadata;  // as stored if not JSON
        j["model_id"] = metadata.is_object() ? parse_model_id( metadata ) : 0;  // what the frames will carry
    }
    return j.dump();
}


}  // namespace nn
}  // namespace librealsense
