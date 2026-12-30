// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#ifndef LIBREALSENSE_RS2_HEALTH_HPP
#define LIBREALSENSE_RS2_HEALTH_HPP

#include "rs_types.hpp"
#include "rs_device.hpp"
#include "rs_internal.hpp"
#include "../h/rs_health.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

struct rs2_health_callback
{
    virtual void on_report( rs2_health_report * report ) = 0;
    virtual void release() = 0;
    virtual ~rs2_health_callback() {}
};
typedef std::shared_ptr< rs2_health_callback > rs2_health_callback_sptr;

namespace rs2
{
    struct health_error
    {
        int code;
        std::string description;
        double timestamp;  // ms, on the clock of health_report::get_timestamp()
    };

    /**
     * \brief What the camera sent on one health channel. The getters of other channels' data return nothing, so they can be
     * called without checking the channel first.
     */
    class health_report
    {
    public:
        explicit health_report( std::shared_ptr< rs2_health_report > report )
            : _report( std::move( report ) )
        {
        }

        rs2_health_channel get_channel() const
        {
            rs2_error * e = nullptr;
            auto channel = rs2_health_report_get_channel( _report.get(), &e );
            error::handle( e );
            return channel;
        }

        // When the camera sent the report: ms on the camera's clock, one clock for all the channels
        double get_timestamp() const
        {
            rs2_error * e = nullptr;
            auto timestamp = rs2_health_report_get_timestamp( _report.get(), &e );
            error::handle( e );
            return timestamp;
        }

        // The camera's number of the report in its channel: 0 to 255, and then 0 again. Reports without data are counted but
        // not passed on, so a gap does not mean that a report was lost: get_lost_reports() tells that
        unsigned get_sequence_number() const
        {
            rs2_error * e = nullptr;
            auto number = rs2_health_report_get_sequence_number( _report.get(), &e );
            error::handle( e );
            return number;
        }

        // The time of get_timestamp() as the camera sent it: microseconds, starting again from 0 every 71.6 minutes
        unsigned get_report_time() const
        {
            rs2_error * e = nullptr;
            auto time = rs2_health_report_get_report_time( _report.get(), &e );
            error::handle( e );
            return time;
        }

        // Errors or log records the camera dropped since the previous report of the channel
        unsigned get_lost_items() const
        {
            rs2_error * e = nullptr;
            unsigned items = 0;
            rs2_health_report_get_lost( _report.get(), &items, nullptr, &e );
            error::handle( e );
            return items;
        }

        // Reports of the channel that did not reach the SDK since the previous one
        unsigned get_lost_reports() const
        {
            rs2_error * e = nullptr;
            unsigned reports = 0;
            rs2_health_report_get_lost( _report.get(), nullptr, &reports, &e );
            error::handle( e );
            return reports;
        }

        std::vector< health_error > get_errors() const
        {
            rs2_error * e = nullptr;
            int const count = rs2_health_report_get_errors_count( _report.get(), &e );
            error::handle( e );
            std::vector< health_error > errors;
            for( int i = 0; i < count; ++i )
            {
                int code = 0;
                const char * description = nullptr;
                rs2_time_t timestamp = 0;
                rs2_health_report_get_error( _report.get(), i, &code, &description, &timestamp, &e );
                error::handle( e );
                errors.push_back( health_error{ code, description, timestamp } );
            }
            return errors;
        }

        // FW log records, for firmware_logger::parse_log()
        std::vector< firmware_log_message > get_logs() const
        {
            rs2_error * e = nullptr;
            int const count = rs2_health_report_get_logs_count( _report.get(), &e );
            error::handle( e );
            std::vector< firmware_log_message > logs;
            for( int i = 0; i < count; ++i )
            {
                std::shared_ptr< rs2_firmware_log_message > log( rs2_health_report_get_log( _report.get(), i, &e ),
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
            bool const valid = rs2_health_report_get_temperature( _report.get(), temperature, &celsius, &e ) != 0;
            error::handle( e );
            return valid;
        }

        // The report as the camera sent it: get_data_size() bytes, valid as long as this report
        const uint8_t * get_data() const
        {
            rs2_error * e = nullptr;
            auto data = rs2_health_report_get_data( _report.get(), nullptr, &e );
            error::handle( e );
            return data;
        }

        int get_data_size() const
        {
            rs2_error * e = nullptr;
            int size = 0;
            rs2_health_report_get_data( _report.get(), &size, &e );
            error::handle( e );
            return size;
        }

    private:
        std::shared_ptr< rs2_health_report > _report;
    };

    template< class T >
    class health_callback : public rs2_health_callback
    {
        T _on_report;

    public:
        explicit health_callback( T on_report )
            : _on_report( std::move( on_report ) )
        {
        }

        void on_report( rs2_health_report * report ) override
        {
            _on_report( health_report( std::shared_ptr< rs2_health_report >( report, rs2_delete_health_report ) ) );
        }

        void release() override { delete this; }
    };

    /**
     * \brief Errors, FW logs and temperatures that the camera sends on its own, with no polling and no stream to open.
     * Empty (false in a condition) when the camera or its FW has no health monitor, and for a device read from a file that
     * has no health reports. The channels an application started are turned off when its last handle of the device goes away.
     *
     * A rs2::recorder saves the reports of the started channels. In playback, start() lets the reports of a channel through:
     * they come when they came in the recording, while a sensor streams, and the period and the log severity change nothing.
     * If the recording has no streams, start() plays it: pause() before, and resume() after, to start several channels
     * together. After a seek the reports go on from the new position. A callback in playback runs on the thread that reads
     * the file: it must not control the playback.
     * \code{.cpp}
     * rs2::health_monitor health( dev );
     * if( health )
     * {
     *     health.set_callback( []( rs2::health_report report ) {
     *         for( auto & e : report.get_errors() )
     *             std::cout << e.code << ": " << e.description << std::endl;
     *     } );
     *     health.start( RS2_HEALTH_CHANNEL_ERRORS );
     * }
     * \endcode
     */
    class health_monitor : public device
    {
    public:
        static constexpr unsigned default_period_ms = 1000;

        health_monitor() : device() {}

        health_monitor( device d ) : device( d.get() )
        {
            rs2_error * e = nullptr;
            if( ! rs2_is_device_extendable_to( _dev.get(), RS2_EXTENSION_HEALTH_MONITOR, &e ) || e )
                _dev.reset();
            error::handle( e );
        }

        /**
         * Set the callback, void( rs2::health_report ), that receives each report that has data, of every channel.
         * It is called on an SDK thread, one report at a time. A callback that holds this device keeps it from being
         * destroyed, and it must not release the device's last handle. While the errors channel is active,
         * errors arrive here and not as notifications. If the error polling is on, one from just before the channel started
         * still comes as a notification. One soon after the start, and the last one when the channel stops, may come both ways.
         */
        template< class T >
        void set_callback( T on_report ) const
        {
            rs2_error * e = nullptr;
            rs2_health_set_callback_cpp( _dev.get(), new health_callback< T >( std::move( on_report ) ), &e );
            error::handle( e );
        }

        // Start a channel, or change the period of one that is started. New errors do not wait for the period.
        // It throws when the camera refuses, e.g. a period that it does not support, and then nothing has changed on the camera
        void start( rs2_health_channel channel, unsigned period_ms = default_period_ms ) const
        {
            rs2_error * e = nullptr;
            rs2_health_start( _dev.get(), channel, period_ms, &e );
            error::handle( e );
        }

        // Once it returns, the callback is not called for the channel (unless the callback itself called it)
        void stop( rs2_health_channel channel ) const
        {
            rs2_error * e = nullptr;
            rs2_health_stop( _dev.get(), channel, &e );
            error::handle( e );
        }

        rs2_health_channel_state get_state( rs2_health_channel channel ) const
        {
            rs2_error * e = nullptr;
            auto state = rs2_health_get_state( _dev.get(), channel, &e );
            error::handle( e );
            return state;
        }

        // Lowest severity of the log records: any but RS2_LOG_SEVERITY_DEBUG, RS2_LOG_SEVERITY_WARN by default
        void set_log_severity( rs2_log_severity severity ) const
        {
            rs2_error * e = nullptr;
            rs2_health_set_log_severity( _dev.get(), severity, &e );
            error::handle( e );
        }

        rs2_log_severity get_log_severity() const
        {
            rs2_error * e = nullptr;
            auto severity = rs2_health_get_log_severity( _dev.get(), &e );
            error::handle( e );
            return severity;
        }
    };
}
#endif
