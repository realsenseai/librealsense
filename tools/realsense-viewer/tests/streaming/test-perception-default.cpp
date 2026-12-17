// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "viewer-test-helpers.h"


// Perception streams don't all share a common FPS (e.g. XYZRGB32F only at 15), so check the Viewer still opens
// the panel on a streamable default selection: Start is enabled and frames arrive
VIEWER_TEST( "streaming", "perception_default_profile" )
{
    auto & model = test.find_first_device_or_exit();

    for( auto && sub : model.subdevices )
    {
        if( ! sub->perception || sub->profiles.empty() )
            continue;

        IM_CHECK( sub->is_selected_combination_supported() );
        // Start what the Viewer allows alone: object detection waits for a Color stream by design
        if( std::any_of( sub->stream_enabled.begin(), sub->stream_enabled.end(), [&]( std::pair< const int, bool > const & kv )
                         { return kv.second && model.stream_blocker( *sub, kv.first ); } ) )
            continue;
        test.click_stream_toggle_on( model, sub );
        IM_CHECK( test.all_streams_alive() );
        test.click_stream_toggle_off( model, sub );
        test.sleep( 1.0f );
    }

    IM_CHECK( ! model.is_streaming() );
}
