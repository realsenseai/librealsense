// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/rum/rum-config.cpp
//#cmake:add-file ../../common/rs-config.cpp

#include <unit-tests/test.h>
#include <src/rum/rum-config.h>
#include <common/rs-config.h>

#include <rsutils/json.h>
#include <rsutils/json-config.h>
#include <rsutils/os/special-folder.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>

using librealsense::rum::rum_config;


static void set_env( char const * value )  // empty = unset
{
#ifdef _WIN32
    _putenv_s( "RS2_RUM_CLOUD_ENABLED", value );
#else
    setenv( "RS2_RUM_CLOUD_ENABLED", value, 1 );
#endif
}


// A user file and a machine file in the temp folder; nullptr contents = no such file
struct config_files
{
    std::string const user = rsutils::os::get_special_folder( rsutils::os::special_folder::temp_folder ) + "/rum-test-user.json";
    std::string const machine = rsutils::os::get_special_folder( rsutils::os::special_folder::temp_folder ) + "/rum-test-machine.json";

    config_files( char const * user_contents, char const * machine_contents )
    {
        set_env( "" );
        write( user, user_contents );
        write( machine, machine_contents );
    }
    ~config_files()
    {
        set_env( "" );
        std::remove( user.c_str() );
        std::remove( machine.c_str() );
    }

    static void write( std::string const & filename, char const * contents )
    {
        std::remove( filename.c_str() );
        if( contents )
            std::ofstream( filename ) << contents;
    }

    bool enabled() const { return rum_config( user, machine ).is_cloud_enabled(); }
};

static char const * const YES = "{ \"rum_cloud_enabled\": \"1\" }";
static char const * const NO = "{ \"rum_cloud_enabled\": \"0\" }";
static char const * const OTHER_SETTINGS = "{ \"viewer\": \"1\" }";


TEST_CASE( "machine answer applies when the user has not chosen", "[rum]" )
{
    CHECK( config_files( nullptr, YES ).enabled() );
    CHECK( config_files( OTHER_SETTINGS, YES ).enabled() );
    CHECK_FALSE( config_files( nullptr, NO ).enabled() );
    CHECK_FALSE( config_files( nullptr, nullptr ).enabled() );
}

TEST_CASE( "the user's choice wins", "[rum]" )
{
    CHECK_FALSE( config_files( NO, YES ).enabled() );
    CHECK( config_files( YES, NO ).enabled() );
}

TEST_CASE( "a hand-edited user file is never overridden", "[rum]" )
{
    for( auto contents : { "{ \"rum_cloud_enabled\": false }", "{ \"rum_cloud_enabled\": \"\" }", "{ \"rum_cloud_enabled\": \"0\", }", "" } )
    {
        CAPTURE( contents );
        CHECK_FALSE( config_files( contents, YES ).enabled() );
    }
}

TEST_CASE( "a bad machine file is not consent", "[rum]" )
{
    for( auto contents : { "", "{ \"rum_cloud", "[]", "{ \"rum_cloud_enabled\": true }", "{ \"rum_cloud_enabled\": \"yes\" }" } )
    {
        CAPTURE( contents );
        CHECK_FALSE( config_files( nullptr, contents ).enabled() );
    }
}

TEST_CASE( "env var against the machine answer", "[rum]" )
{
    {
        config_files files( nullptr, YES );
        set_env( "0" );
        CHECK_FALSE( files.enabled() );
    }
    {
        config_files files( nullptr, NO );
        set_env( "1" );
        CHECK_FALSE( files.enabled() );  // a machine-wide No is a saved opt-out
    }
    {
        config_files files( nullptr, nullptr );
        set_env( "1" );
        CHECK( files.enabled() );
    }
}

TEST_CASE( "the Viewer knows when the user file can't be read", "[rum]" )
{
    for( auto contents : { "{ \"rum_cloud_enabled\": \"0\", }", "[]", "" } )
    {
        CAPTURE( contents );
        config_files files( contents, YES );
        CHECK( rs2::config_file( files.user ).load_failed() );
    }
    for( auto contents : { (char const *)nullptr, "{}", OTHER_SETTINGS, NO } )
    {
        config_files files( contents, YES );
        CHECK_FALSE( rs2::config_file( files.user ).load_failed() );
    }
}

TEST_CASE( "saving a choice leaves the machine file alone", "[rum]" )
{
    config_files files( nullptr, YES );
    rum_config( files.user, files.machine ).set_cloud_enabled( false );
    CHECK_FALSE( files.enabled() );
    CHECK( rsutils::json_config::load_from_file( files.machine ).nested( "rum_cloud_enabled" ).string_ref_or_empty() == "1" );
}
