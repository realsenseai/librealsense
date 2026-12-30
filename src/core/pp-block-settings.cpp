// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "pp-block-settings.h"

#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/json.h>


namespace librealsense {


std::string get_recorded_pp_settings( processing_blocks const & blocks )
{
    auto recorded = rsutils::json::object();
    for( auto & block : blocks )
    {
        auto with_settings = std::dynamic_pointer_cast< pp_block_with_settings >( block );
        if( ! with_settings )
            continue;
        auto const & name = block->get_info( RS2_CAMERA_INFO_NAME );
        try
        {
            auto settings = with_settings->get_settings();
            if( ! settings.is_null() )
                recorded[name] = std::move( settings );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Failed to get the settings of '" << name << "' to record: " << e.what() );
        }
    }
    return recorded.empty() ? std::string() : recorded.dump();
}


rsutils::json find_recorded_pp_settings( std::string const & recorded, std::string const & block_name )
{
    if( recorded.empty() )
        return {};
    try
    {
        auto settings = rsutils::json::parse( recorded );
        auto it = settings.find( block_name );
        if( it != settings.end() )
            return *it;
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "Failed to read the recorded settings of '" << block_name << "': " << e.what() );
    }
    return {};
}


}  // namespace librealsense
