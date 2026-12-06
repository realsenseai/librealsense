// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "viewer-test-helpers.h"


// The viewer's initial depth resolution must be the SDK default depth profile, unless embedded decimation pins it
VIEWER_TEST( "controls", "default_depth_resolution" )
{
    auto & model = test.find_first_device_or_exit();

    for( auto && sub : model.subdevices )
    {
        bool decimation = false;
        for( auto && ef : sub->embedded_filters )
        {
            auto f = ef->get_filter();
            if( f && f->get_type() == RS2_EMBEDDED_FILTER_TYPE_DECIMATION )
                decimation = f->supports( RS2_OPTION_EMBEDDED_FILTER_ENABLED )
                               ? f->get_option( RS2_OPTION_EMBEDDED_FILTER_ENABLED ) != 0
                               : ef->is_decimation_filter_dpp_enabled();
        }
        if( decimation )
            continue;

        for( auto && profile : sub->s->get_stream_profiles() )
        {
            auto vp = profile.as< rs2::video_stream_profile >();
            if( ! vp || ! profile.is_default() || profile.stream_type() != RS2_STREAM_DEPTH )
                continue;
            std::pair< int, int > expected( vp.width(), vp.height() );
            auto actual = sub->ui.is_multiple_resolutions ? sub->ui.selected_stream_to_res[RS2_STREAM_DEPTH]
                                                          : sub->res_values[sub->ui.selected_res_id];
            IM_CHECK_EQ( actual.first, expected.first );
            IM_CHECK_EQ( actual.second, expected.second );
        }
    }
}
