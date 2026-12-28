// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#ifndef LIBREALSENSE_RS2_HEALTH_HPP
#define LIBREALSENSE_RS2_HEALTH_HPP

#include "rs_types.hpp"
#include "rs_frame.hpp"
#include "rs_sensor.hpp"
#include "rs_internal.hpp"
#include "../h/rs_health.h"

#include <memory>
#include <string>
#include <vector>

namespace rs2
{
    struct health_error
    {
        int code;
        std::string description;
        double timestamp;  // ms, on the clock of frame::get_timestamp()
    };

    /**
     * \brief One report of a health channel, live or from a file. The getters of other channels' data return nothing, so
     * they can be called without checking the channel first. The report as the camera sent it is in get_data(), and the
     * numbers the camera gave it, which wrap, are in the metadata: see rs_health.h.
     */
    class health_frame : public frame
    {
    public:
        health_frame( const frame & f )
            : frame( f )
        {
            rs2_error * e = nullptr;
            if( ! f || ( rs2_is_frame_extendable_to( f.get(), RS2_EXTENSION_HEALTH_FRAME, &e ) == 0 && ! e ) )
                reset();
            error::handle( e );
        }

        rs2_health_channel get_channel() const { return rs2_health_channel( get_profile().stream_index() ); }

        // Errors or log records the camera dropped since the previous frame of the channel
        unsigned get_lost_items() const
        {
            rs2_error * e = nullptr;
            unsigned items = 0;
            rs2_health_frame_get_lost( get(), &items, nullptr, &e );
            error::handle( e );
            return items;
        }

        // Reports of the channel that were lost on their way from the camera since the previous frame
        unsigned get_lost_reports() const
        {
            rs2_error * e = nullptr;
            unsigned reports = 0;
            rs2_health_frame_get_lost( get(), nullptr, &reports, &e );
            error::handle( e );
            return reports;
        }

        std::vector< health_error > get_errors() const
        {
            rs2_error * e = nullptr;
            int const count = rs2_health_frame_get_errors_count( get(), &e );
            error::handle( e );
            std::vector< health_error > errors;
            for( int i = 0; i < count; ++i )
            {
                int code = 0;
                const char * description = nullptr;
                rs2_time_t timestamp = 0;
                rs2_health_frame_get_error( get(), i, &code, &description, &timestamp, &e );
                error::handle( e );
                errors.push_back( health_error{ code, description, timestamp } );
            }
            return errors;
        }

        // FW log records, for firmware_logger::parse_log()
        std::vector< firmware_log_message > get_logs() const
        {
            rs2_error * e = nullptr;
            int const count = rs2_health_frame_get_logs_count( get(), &e );
            error::handle( e );
            std::vector< firmware_log_message > logs;
            for( int i = 0; i < count; ++i )
            {
                std::shared_ptr< rs2_firmware_log_message > log( rs2_health_frame_get_log( get(), i, &e ),
                                                                 rs2_delete_fw_log_message );
                error::handle( e );
                logs.push_back( firmware_log_message( log ) );
            }
            return logs;
        }

        // Returns false, and leaves `celsius` as is, when the camera did not measure this temperature
        bool get_temperature( rs2_health_temperature temperature, float & celsius ) const
        {
            rs2_error * e = nullptr;
            bool const valid = rs2_health_frame_get_temperature( get(), temperature, &celsius, &e ) != 0;
            error::handle( e );
            return valid;
        }
    };

    /**
     * \brief The sensor of the errors, FW logs, temperatures and metrics that the camera reports on its own. A camera, or a
     * FW, without a health monitor has no such sensor. Each channel is a stream, and can be opened and closed while the
     * others run. The period of each channel, and the lowest severity of the logs, are options: they can be set at any time.
     * In a pipeline each health frame comes once, with the next frameset, and never delays the other streams. If framesets are
     * not read for long, only the last 8 health frames are kept. Without other streams every health frame is a frameset.
     * The camera sends the FW logs, temperatures and metrics in turns: with several on, each may come slower than its period.
     * With RS2_OPTION_ERROR_POLLING_ENABLED also on, an error arrives both as a notification and in a frame.
     * \code{.cpp}
     * auto health = dev.first< rs2::health_sensor >();
     * health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, 5000 );
     * health.open( { health.get_profile( RS2_HEALTH_CHANNEL_ERRORS ), health.get_profile( RS2_HEALTH_CHANNEL_TEMPERATURES ) } );
     * health.start( []( rs2::frame f ) {
     *     for( auto & e : f.as< rs2::health_frame >().get_errors() )
     *         std::cout << e.code << ": " << e.description << std::endl;
     * } );
     * \endcode
     */
    class health_sensor : public sensor
    {
    public:
        health_sensor( sensor s )
            : sensor( s.get() )
        {
            rs2_error * e = nullptr;
            if( _sensor && rs2_is_sensor_extendable_to( _sensor.get(), RS2_EXTENSION_HEALTH_SENSOR, &e ) == 0 && ! e )
                _sensor.reset();
            error::handle( e );
        }

        operator bool() const { return _sensor.get() != nullptr; }

        // Throws when there is no such channel, which can only be the case in a file
        stream_profile get_profile( rs2_health_channel channel ) const
        {
            for( auto & profile : get_stream_profiles() )
                if( profile.stream_index() == channel )
                    return profile;
            throw error( std::string( rs2_health_channel_to_string( channel ) ) + " is not in this health sensor" );
        }
    };
}
#endif
