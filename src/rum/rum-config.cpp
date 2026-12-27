// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "rum-config.h"
#include "rum-machine-consent.h"

#include <librealsense2/rs.h>  // RS2_CONFIG_FILENAME

#include <rsutils/os/special-folder.h>
#include <rsutils/os/atomic-write-file.h>
#include <rsutils/json.h>
#include <rsutils/json-config.h>
#include <rsutils/easylogging/easyloggingpp.h>

#include <cerrno>
#include <cstdlib>
#include <fstream>

using json = rsutils::json;


namespace librealsense {
namespace rum {


namespace {


std::string default_config_path()
{
    return rsutils::os::get_special_folder( rsutils::os::special_folder::app_data ) + RS2_CONFIG_FILENAME;
}


bool parse_bool( std::string const & s )
{
    return s == "1";   // anything else (incl. "0", empty, malformed) -> opt-out
}


bool file_exists( std::string const & filename )
{
    errno = 0;
    return std::ifstream( filename ).good() || errno != ENOENT;
}


}  // namespace


rum_config & rum_config::instance()
{
    static rum_config inst( default_config_path(), machine_config_path() );
    return inst;
}


rum_config::rum_config( std::string filename, std::string machine_filename )
    : _filename( std::move( filename ) )
    , _machine_filename( std::move( machine_filename ) )
{
}


json rum_config::load_config() const
{
    try
    {
        auto j = rsutils::json_config::load_from_file( _filename );
        if( j.is_object() )
            return j;
    }
    catch( ... )
    {
    }
    return rsutils::missing_json;
}


bool rum_config::save_config( json const & j )
{
    return rsutils::os::atomic_write_file( _filename, j.dump( 2 ) );
}


bool rum_config::is_cloud_enabled() const
{
    std::string config_str;
    {
        std::lock_guard< std::mutex > lk( _mutex );
        auto const j = load_config();
        if( j.exists() )
            config_str = j.nested( "rum_cloud_enabled", &json::is_string ).string_ref_or_empty();
        // A user file that can't be parsed may hold a choice, so it isn't the same as having none
        if( j.exists() ? ! j.contains( "rum_cloud_enabled" ) : ! file_exists( _filename ) )
            config_str = read_machine_consent( _machine_filename );
    }
    bool const config_consent = ! config_str.empty() && parse_bool( config_str );

    // Env override: =0 always disables (kill switch); =1 enables only if there is no saved opt-out.
    // The env var can never turn upload on against a saved opt-out.
    auto env = std::getenv( "RS2_RUM_CLOUD_ENABLED" );
    if( env && *env )
    {
        if( ! parse_bool( env ) )
            return false;
        return config_str.empty() || config_consent;
    }
    return config_consent;
}


void rum_config::set_cloud_enabled( bool enabled )
{
    std::lock_guard< std::mutex > lk( _mutex );
    auto j = load_config();
    if( ! j.exists() )
        j = json::object();
    // Store as "1"/"0" (string) to match the viewer's config_file; a native bool would
    // make the first-run popup re-prompt.
    j["rum_cloud_enabled"] = enabled ? "1" : "0";
    if( ! save_config( j ) )
        LOG_WARNING( "RUM: failed to persist rum_cloud_enabled to " << _filename );
}


}  // namespace rum
}  // namespace librealsense
