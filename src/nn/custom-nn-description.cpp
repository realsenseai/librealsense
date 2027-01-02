// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "custom-nn-description.h"

#include <rsutils/easylogging/easyloggingpp.h>

namespace librealsense {

custom_nn_description::custom_nn_description( std::function< nn::stored_model() > read_stored )
    : _read_stored( std::move( read_stored ) )
{
}

void custom_nn_description::read()
{
    std::shared_ptr< const nn::model_description > description;
    try
    {
        auto stored = _read_stored();
        if( stored.block.present )
            description = nn::parse_model_description( stored.metadata, stored.block.generation );
        else
            LOG_WARNING( "No Custom NN model is installed" );
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "Custom NN tensors are not described: " << e.what() );
    }
    if( description )
        for( auto const & out : description->outputs )
            if( ! out.dense )
                LOG_ERROR( "Custom NN output '" << out.name << "' is not laid out densely; its tensor is exposed raw" );
    std::lock_guard< std::mutex > lock( _mutex );
    _description = std::move( description );
    _logged_generation = 0;
}

// NN_INFO describes the stored model, which the camera runs from its next boot: until then, frames of the one it runs stay raw
std::shared_ptr< const nn::model_description > custom_nn_description::get( uint32_t frame_generation )
{
    std::lock_guard< std::mutex > lock( _mutex );
    if( _description && frame_generation && frame_generation != _description->generation
        && frame_generation != _logged_generation )
    {
        _logged_generation = frame_generation;
        LOG_WARNING( "The camera runs a Custom NN model other than the installed one; its tensors are exposed raw "
                     "until the camera is reset" );
    }
    return _description;
}

}  // namespace librealsense
