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
        .def_readonly( "timestamp", &rs2::health_error::timestamp, "When it occurred: ms, on the clock of health_frame.get_timestamp()" )
        .def( "__repr__", []( rs2::health_error const & self ) {
            return "<" SNAME ".health_error: " + std::to_string( self.code ) + " " + self.description + ">";
        } );

    py::class_< rs2::health_frame, rs2::frame >( m, "health_frame",
        "One report of a health channel, live or from a file. The getters of other channels' data return nothing, so they can be "
        "called without checking the channel first. get_data() is the report as the camera sent it; its number and time, which "
        "wrap, are the frame_counter and frame_timestamp metadata" )
        .def( py::init< rs2::frame >(), "frame"_a )
        .def( "get_channel", &rs2::health_frame::get_channel, "The channel that the report belongs to" )
        .def( "get_lost_items", &rs2::health_frame::get_lost_items,
              "Errors or log records the camera dropped since the previous frame of the channel" )
        .def( "get_lost_reports", &rs2::health_frame::get_lost_reports,
              "Reports of the channel that were lost on their way from the camera since the previous frame" )
        .def( "get_errors", &rs2::health_frame::get_errors, "The errors, the oldest first" )
        .def( "get_logs", &rs2::health_frame::get_logs, "The FW log records, for firmware_logger.parse_log(), the oldest first" )
        .def( "get_temperature", []( rs2::health_frame const & self, rs2_health_temperature temperature ) -> py::object {
            float celsius;
            if( ! self.get_temperature( temperature, celsius ) )
                return py::none();
            return py::float_( celsius );
        }, "A temperature in degrees Celsius, or None when the camera did not measure it", "temperature"_a );

    py::class_< rs2::health_sensor, rs2::sensor, py_holder< rs2::health_sensor > >( m, "health_sensor",
        "The errors, FW logs, temperatures and metrics that the camera reports on its own, a stream for each health_channel. They "
        "can be opened and closed while the others run, and their periods are options" )
        .def( py::init< rs2::sensor >(), "sensor"_a )
        .def( "get_profile", &rs2::health_sensor::get_profile, "The stream profile of a channel", "channel"_a );

    // Bound after the classes are registered, so the generated stubs name Python types
    py::class_< rs2::sensor, rs2::options, py_holder< rs2::sensor > >( m.attr( "sensor" ) )
        .def( BIND_DOWNCAST( sensor, health_sensor ) );
    py::class_< rs2::frame >( m.attr( "frame" ) ).def( BIND_DOWNCAST( frame, health_frame ) );
    /** end rs_health.hpp **/
}
