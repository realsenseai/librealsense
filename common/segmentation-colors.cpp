// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "segmentation-colors.h"
#include "labeled-point-cloud-utilities.h"
#include "device-model.h"
#include "rs-config.h"
#include <rsutils/string/string-utilities.h>

namespace rs2
{
    static std::string segmentation_color_key( rs2_segmentation_class segmentation_class )
    {
        return configurations::viewer::segmentation_color_root
             + rsutils::string::to_lower( rs2_segmentation_class_to_string( segmentation_class ) );
    }

    static segmentation_class_colors segmentation_colors;

    segmentation_class_colors const & get_segmentation_colors() { return segmentation_colors; }

    void load_segmentation_colors()
    {
        for( int i = 0; i < RS2_SEGMENTATION_CLASS_COUNT; ++i )
        {
            auto const c = rs2_segmentation_class( i );
            unsigned r, g, b;
            if( 3 == sscanf( config_file::instance().get( segmentation_color_key( c ).c_str(), "" ).c_str(), "#%2x%2x%2x", &r, &g, &b ) )
                segmentation_colors[i] = { r / 255.f, g / 255.f, b / 255.f };
            else
                segmentation_colors[i] = labeled_point_cloud_utilities::get_segmentation_class_color3f( c );
        }
    }

    void set_segmentation_color( rs2_segmentation_class segmentation_class, const float3 & color )
    {
        char value[8];
        snprintf( value, sizeof( value ), "#%02X%02X%02X", to_color_byte( color.x ), to_color_byte( color.y ), to_color_byte( color.z ) );
        config_file::instance().set( segmentation_color_key( segmentation_class ).c_str(), value );
        segmentation_colors[segmentation_class] = color;
    }
}
