// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.
#pragma once

#include <rsutils/version.h>


namespace librealsense {


using firmware_version = rsutils::version;

// For firmware branches that share a build sequence but use different patch numbers.
inline firmware_version firmware_series_build( firmware_version const & fw )
{
    return { fw.get_major(), fw.get_minor(), 0, fw.get_build() };
}


}
