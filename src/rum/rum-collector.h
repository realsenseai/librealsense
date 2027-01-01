// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <rsutils/json-fwd.h>

#include <string>
#include <mutex>
#include <map>
#include <set>
#include <utility>


namespace librealsense {
namespace rum {


// Path of the on-disk report file (<app-data>/rum/rum.json) — the single source of truth for the
// location; the viewer asks for it via the C-API rather than re-deriving it.
std::string report_path();


// Process-wide collector of RUM data: SDK metadata plus per-device tallies filled by the hooks.
// The report nests everything under the device it belongs to: device -> streams -> filters, and
// device -> options. Holds only what isn't in the report file yet. Thread-safe.
class rum_collector
{
public:
    static rum_collector & instance();

    // Record a created device, keyed by "<name>-<connection>"; connection / fw / mipi are stored as
    // values. `serial` is used ONLY in memory to count distinct units this session (reconnects of
    // the same serial don't recount); it is never serialized or uploaded - only the count is.
    void record_device( std::string const & device_key,
                        std::string const & connection,
                        std::string const & fw_version,
                        std::string const & mipi_driver_version,
                        std::string const & serial );

    // Record an opened stream config under its device, keyed by a stream label.
    void record_stream( std::string const & device_key, std::string const & stream_label );

    // Add streamed seconds (start->stop) to a stream's running total, under its device.
    void record_stream_duration( std::string const & device_key, std::string const & stream_label, double seconds );

    // Record an option set to a non-default value, under its device; tallies set-count and last value.
    void record_option_change( std::string const & device_key, std::string const & option, float value );

    // Add a filter name that counts as user-facing post-processing (a sensor's recommended block).
    void add_recommended_filter( std::string const & name );

    // Record that a recommended filter processed a frame, attributed to its device. Non-recommended ignored.
    void record_filter( std::string const & device_key, std::string const & name );

    // Record a raised notification, tallied per category (top-level, not per-device).
    void record_notification( std::string const & category );

    // Name this application run; the last name set is the one counted, once per process.
    void record_app( std::string const & name );

    // Add what was recorded since the last flush to the local file. No network.
    void flush();

private:
    rum_collector() = default;

    // Fold the report already on disk into the in-memory tallies, so data accumulates across sessions
    // and apps until an upload takes the file. Call with _mutex and the file lock held.
    void merge_saved_report();

    // The report as it stands, with no size limit applied.
    rsutils::json build_report() const;

    // Count this run once, under the last name set, moving it from the name it was counted under before.
    void count_app();

    // Drop recorded data until the report's compact form fits the size limit, rebuilding it as it
    // goes. Call with _mutex held.
    void trim_to_limit( rsutils::json & report );

    struct stream_stat
    {
        int count = 0;
        double duration_seconds = 0.0;
    };
    struct device_stat
    {
        std::string connection, fw_version, mipi_driver_version;
        int count = 0;                        // peak distinct units, carried (max-merged) from prior batches
        bool seen_this_session = false;       // RAM only
        bool unsaved = true;                  // RAM only; used since the last flush, so belongs in the report
        std::set< std::string > serials;      // distinct serials seen this session; RAM only, never serialized
        std::map< std::string, stream_stat > streams;                    // stream label -> stat
        std::map< std::string, std::pair< int, float > > options;        // option -> (set_count, last_value)
        std::map< std::string, int > filters;                            // recommended filter name -> use count
    };

    // Only record_device adds; every other recorder attributes to an already-known device or drops.
    device_stat * find_device( std::string const & device_key );

    mutable std::mutex _mutex;
    std::string _source_id;         // the one in rum.json, or created on first run
    std::map< std::string, device_stat > _devices;    // "<name>-<connection>" -> tallies
    std::set< std::string > _recommended_filters;     // gate for record_filter
    std::map< std::string, int > _notification_counts;
    std::map< std::string, int > _app_counts;         // app name -> runs
    std::string _app_name;                            // this run's name
    std::string _counted_app_name;                    // the name this run is already counted under
};


}  // namespace rum
}  // namespace librealsense
