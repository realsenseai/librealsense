// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rs2
{
    class ux_window;
    class viewer_model;
    class stream_dashboard;

    // The device panel's Health Monitor section: the camera's errors and FW logs go to the Output window, and its
    // temperature to a bar and a graph
    class health_model
    {
    public:
        health_model( const device & dev, viewer_model & viewer );
        ~health_model();

        bool supported() const { return bool( _monitor ); }

        // `id` tells the devices apart
        void draw( ux_window & window, viewer_model & viewer, const std::string & id, float windows_width,
                   std::vector< std::function< void() > > & draw_later, std::string & error_message );

    private:
        struct channel
        {
            rs2_health_channel id;
            const char * name;
            const char * tooltip;
            bool ticked;
            bool started;
        };
        struct shared_state;  // with the callback

        void start( channel & c, viewer_model & viewer );
        void stop( channel & c );
        void switch_on( viewer_model & viewer );
        void switch_off();
        void pause_error_polling( bool pause );
        const char * status() const;  // of the section's header; empty when all is well
        void draw_switch( ux_window & window, viewer_model & viewer, const std::string & id, float right, float y,
                          std::string & error_message );
        void draw_channels( viewer_model & viewer, const std::string & id );
        void draw_severity( const std::string & id );
        void draw_period( viewer_model & viewer, const std::string & id );
        void draw_temperature( float right );
        void draw_lost();
        void show_graph( viewer_model & viewer );

        health_monitor _monitor;
        bool _is_playback;
        std::string _serial;
        std::shared_ptr< shared_state > _state;
        std::vector< channel > _channels;
        bool _on = false;
        bool _pauses_error_polling = false;
        float _error_polling = 0;  // before the pause
        std::string _unavailable;  // why the camera can't send health reports over this connection
        int _severity;
        int _period_ms;
        std::weak_ptr< stream_dashboard > _graph;
    };
}
