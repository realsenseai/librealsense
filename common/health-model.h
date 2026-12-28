// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace rs2
{
    class ux_window;
    class viewer_model;
    class stream_dashboard;

    // The errors that health already showed, so that their copies from the error polling are not shown. From any thread.
    class shown_health_errors
    {
    public:
        // Returns whether it is the first time
        bool add( const std::string & serial, const std::string & error )
        {
            std::lock_guard< std::mutex > lock( _mutex );
            return _devices[serial].errors.insert( error ).second;
        }

        bool contains( const std::string & serial, const std::string & error ) const
        {
            std::lock_guard< std::mutex > lock( _mutex );
            auto it = _devices.find( serial );
            return it != _devices.end() && it->second.is_active && it->second.errors.count( error );
        }

        // While reports don't arrive, the polled errors are all there is
        void set_active( const std::string & serial, bool is_active )
        {
            std::lock_guard< std::mutex > lock( _mutex );
            _devices[serial].is_active = is_active;
        }

        void clear( const std::string & serial )
        {
            std::lock_guard< std::mutex > lock( _mutex );
            _devices.erase( serial );
        }

    private:
        struct shown
        {
            bool is_active = false;
            std::set< std::string > errors;
        };

        mutable std::mutex _mutex;
        std::map< std::string, shown > _devices;  // by serial number
    };

    // The device panel's section of the health sensor, live or in a file: the camera's errors and FW logs go to the Output window, and its
    // temperature to a bar and a graph
    class health_model
    {
    public:
        health_model( const device & dev, viewer_model & viewer );
        ~health_model();

        bool supported() const { return ! _channels.empty(); }
        bool is_on() const { return _on; }

        // For a file, from any thread: play the recorded channels, again if they were on; the file was stopped
        void play( viewer_model & viewer );
        void on_playback_stopped();

        // `id` tells the devices apart
        void draw( ux_window & window, viewer_model & viewer, const std::string & id, float windows_width,
                   std::vector< std::function< void() > > & draw_later, std::string & error_message );

    private:
        struct channel
        {
            rs2_health_channel id;
            const char * name;
            const char * tooltip;
            rs2_option period;
            bool ticked;
            bool started;
            stream_profile profile;  // none when a file doesn't have the channel
        };
        struct shared_state;  // with the callback

        void start( channel & c, viewer_model & viewer );
        void stop( channel & c );
        void switch_on( viewer_model & viewer );
        void switch_off();
        bool is_overdue( channel const & c ) const;
        const char * status() const;  // of the section's header; empty when all is well
        void draw_switch( ux_window & window, viewer_model & viewer, const std::string & id, float right, float y,
                          std::string & error_message );
        void draw_channels( viewer_model & viewer, const std::string & id );
        void draw_severity( const std::string & id );
        void draw_period( const std::string & id );
        void draw_temperature( float right );
        void draw_lost();
        void show_graph( viewer_model & viewer );

        device _dev;
        rs2::health_sensor _sensor;
        bool _is_playback;
        std::recursive_mutex _mutex;  // of the channels
        std::string _serial;
        std::shared_ptr< shown_health_errors > _shown_errors;
        std::shared_ptr< shared_state > _state;
        std::vector< channel > _channels;
        std::atomic< bool > _on{ false };
        bool _graph_requested = false;  // the dashboards belong to the UI thread
        std::string _unavailable;  // why the camera can't send health reports over this connection
        int _severity;
        int _period_ms;
        std::weak_ptr< stream_dashboard > _graph;
    };
}
