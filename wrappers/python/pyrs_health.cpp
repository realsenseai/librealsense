/* License: Apache 2.0. See LICENSE file in root directory.
Copyright(c) 2026 RealSense, Inc. All Rights Reserved. */

#include "pyrealsense2.h"
#include <librealsense2/hpp/rs_health.hpp>


void init_health( py::module & m )
{
    /** rs_health.hpp **/
    py::class_< rs2::health_error >( m, "health_error", "An error that the camera detected" )
        .def_readonly( "code", &rs2::health_error::code, "The camera's error code" )
        .def_readonly( "description", &rs2::health_error::description, "Name of the error" )
        .def_readonly( "timestamp", &rs2::health_error::timestamp, "When it occurred: ms, on the clock of health_report.get_timestamp()" )
        .def( "__repr__", []( rs2::health_error const & self ) {
            return "<" SNAME ".health_error: " + std::to_string( self.code ) + " " + self.description + ">";
        } );

    py::class_< rs2::health_report >( m, "health_report",
        "What the camera sent on one health channel. The getters of other channels' data return nothing, so they can be called "
        "without checking the channel first" )
        .def( "get_channel", &rs2::health_report::get_channel, "The channel that the report belongs to" )
        .def( "get_timestamp", &rs2::health_report::get_timestamp,
              "When the camera sent the report: ms on the camera's clock, one clock for all the channels" )
        .def( "get_sequence_number", &rs2::health_report::get_sequence_number,
              "The camera's number of the report in its channel: 0 to 255, and then 0 again. Reports without data are counted but "
              "not passed on, so a gap does not mean that a report was lost: get_lost_reports() tells that" )
        .def( "get_report_time", &rs2::health_report::get_report_time,
              "The time of get_timestamp() as the camera sent it: microseconds, starting again from 0 every 71.6 minutes" )
        .def( "get_lost_items", &rs2::health_report::get_lost_items,
              "Errors or log records the camera dropped since the previous report of the channel" )
        .def( "get_lost_reports", &rs2::health_report::get_lost_reports,
              "Reports of the channel that did not reach the SDK since the previous one" )
        .def( "get_errors", &rs2::health_report::get_errors, "The errors, the oldest first" )
        .def( "get_logs", &rs2::health_report::get_logs, "The FW log records, for firmware_logger.parse_log(), the oldest first" )
        .def( "get_temperature", []( rs2::health_report const & self, rs2_health_temperature temperature ) -> py::object {
            float celsius;
            if( ! self.get_temperature( temperature, celsius ) )
                return py::none();
            return py::float_( celsius );
        }, "A temperature in degrees Celsius, or None when the camera did not measure it", "temperature"_a )
        .def( "get_data", []( rs2::health_report const & self ) {
            return py::bytes( reinterpret_cast< const char * >( self.get_data() ), self.get_data_size() );
        }, "The report as the camera sent it, header included, as bytes" );

    // These wait for a running callback, which needs the GIL
    using release_gil = py::call_guard< py::gil_scoped_release >;
    py::class_< rs2::health_monitor, rs2::device, py_holder< rs2::health_monitor > > health_monitor( m, "health_monitor",
        "Errors, FW logs and temperatures that the camera sends on its own, with no polling and no stream to open. False when "
        "the camera or its FW has no health monitor. A device read from a file has one when health reports were recorded: they "
        "come when they came in the recording, while a sensor streams" );
    health_monitor.def( py::init< rs2::device >(), "device"_a )
        .def( "set_callback", []( rs2::health_monitor const & self, std::function< void( rs2::health_report ) > callback ) {
            if( ! callback )
                throw std::invalid_argument( "the health callback can't be None" );
            self.set_callback( rsutils::py::gated( std::move( callback ) ) );
        }, "Set the callback that receives each health_report that has data, of every channel. It is called on an SDK thread, "
           "one report at a time. While the errors channel is active, errors arrive here and not as notifications. "
           "If the error polling is on, one from just before the channel started still comes as a notification. "
           "One soon after the start, and the last one when the channel stops, may come both ways. "
           "In playback it runs on the thread that reads the file, so it must not control the playback",
              "callback"_a, release_gil() )
        .def( "start", &rs2::health_monitor::start, "Start a channel, or change the period of one that is started. New errors do "
              "not wait for the period. It raises when the camera refuses, e.g. a period that it does not support, and then nothing "
              "has changed on the camera",
              "channel"_a, "period_ms"_a = unsigned( rs2::health_monitor::default_period_ms ), release_gil() )
        .def( "stop", &rs2::health_monitor::stop, "Stop a channel. Once it returns, the callback is not called for the channel",
              "channel"_a, release_gil() )
        .def( "get_state", &rs2::health_monitor::get_state, "State of a channel", "channel"_a, release_gil() )
        .def( "set_log_severity", &rs2::health_monitor::set_log_severity,
              "Set the lowest severity of the log records: any but debug", "severity"_a, release_gil() )
        .def( "get_log_severity", &rs2::health_monitor::get_log_severity, "Lowest severity of the log records, warn by default",
              release_gil() );
    health_monitor.attr( "default_period_ms" ) = unsigned( rs2::health_monitor::default_period_ms );
    /** end rs_health.hpp **/
}
