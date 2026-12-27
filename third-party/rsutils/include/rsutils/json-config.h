// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.
#pragma once

#include <rsutils/json-fwd.h>

#include <string>


namespace rsutils {
namespace json_config {


// Load the contents of a file into a JSON object.
json load_from_file( std::string const & filename );

// The machine-wide configuration file, written by the installer. Empty on platforms that don't have one.
std::string machine_config_filename();

// The machine-wide value of a string setting. Empty if the user's file has the key, whatever its value, or can't be
// read or parsed: the user may have decided something there.
std::string machine_setting( std::string const & key,
                             std::string const & user_filename,
                             std::string const & machine_filename = machine_config_filename() );

// Loads configuration settings from 'global' content
json load_app_settings( json const & global,
                        std::string const & application,
                        json_key const & subkey,
                        std::string const & error_context );

// Same as above, but automatically takes the application name from the executable-name
json load_settings( json const & global, json_key const & subkey, std::string const & error_context );


}  // namespace json_config
}  // namespace rsutils
