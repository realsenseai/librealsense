// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "viewer-test-helpers.h"


// A fresh Perception sensor starts on a profile the camera offers, so its toggle is enabled without touching a control
VIEWER_TEST( "streaming", "perception_default_selection" )
{
    auto & model = test.find_first_device_or_exit();

    for( auto && sub : model.subdevices )
        if( sub->perception )
            IM_CHECK( sub->is_selected_combination_supported() );
}
