// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "custom-nn-description.h"

#include <rsutils/easylogging/easyloggingpp.h>

#include <thread>

namespace librealsense {

custom_nn_description::custom_nn_description( std::function< nn::stored_model() > read_stored )
    : _read_stored( std::move( read_stored ) )
{
}

// NN_INFO describes the stored model, which the camera runs from its next boot; frames of another model stay raw
void custom_nn_description::read( uint32_t frame_generation )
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
    if( frame_generation && description && description->generation != frame_generation )
        LOG_WARNING( "The camera runs a Custom NN model other than the installed one; its tensors are exposed raw "
                     "until the camera is reset" );
    std::lock_guard< std::mutex > lock( _mutex );
    _description = std::move( description );
}

std::shared_ptr< const nn::model_description > custom_nn_description::get( uint32_t frame_generation )
{
    std::lock_guard< std::mutex > lock( _mutex );
    if( frame_generation && frame_generation != _reread_generation
        && ( ! _description || _description->generation != frame_generation ) )
    {
        _reread_generation = frame_generation;
        std::weak_ptr< custom_nn_description > weak = shared_from_this();
        std::thread( [weak, frame_generation]
                     {
                         if( auto self = weak.lock() )
                             self->read( frame_generation );
                     } ).detach();
    }
    return _description;
}

}  // namespace librealsense
