// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <librealsense2/rs.h>  // RS2_CONFIG_FILENAME

#include <rsutils/json.h>
#include <rsutils/json-config.h>

#include <string>


namespace librealsense {
namespace rum {


// The machine-wide config file, written by the package installer. Empty on platforms that don't have one.
inline std::string machine_config_path()
{
#ifdef __linux__
    return "/etc/librealsense2/" RS2_CONFIG_FILENAME;
#else
    return {};
#endif
}


// The consent saved in the machine-wide config file: "1", "0", or empty if there is none.
inline std::string read_machine_consent( std::string const & filename = machine_config_path() )
{
    auto const j = rsutils::json_config::load_from_file( filename );
    return j.is_object() ? j.nested( "rum_cloud_enabled", &rsutils::json::is_string ).string_ref_or_empty()
                         : std::string();
}


}  // namespace rum
}  // namespace librealsense
