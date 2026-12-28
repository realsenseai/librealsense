// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <rsutils/json-fwd.h>

#include <string>
#include <mutex>


namespace librealsense {
namespace rum {


// RUM cloud-upload consent. The user's choice is saved in the per-user realsense-config.json, which the viewer's
// config_file also uses; without one, the machine-wide file from the package install applies. Stored as a string so
// SDK and viewer writes agree. (The source_id lives with the report file, not here.)
class rum_config
{
public:
    // Process-wide instance backed by realsense-config.json under the app-data folder, and by the
    // machine-wide file the installer writes.
    static rum_config & instance();

    // Explicit file paths — used by tests to avoid touching the real configs.
    explicit rum_config( std::string filename, std::string machine_filename = {} );

    // Resolved consent: env var, then the user's config key, then the machine-wide one, else false
    // (no decision = no upload).
    bool is_cloud_enabled() const;

    void set_cloud_enabled( bool enabled );

private:
    // Load/save the user's config file (owns _filename). Callers hold _mutex. Missing if it can't be loaded.
    rsutils::json load_config() const;
    bool save_config( rsutils::json const & j );

    std::string _filename;
    std::string _machine_filename;  // read-only here
    mutable std::mutex _mutex;
};


}  // namespace rum
}  // namespace librealsense
