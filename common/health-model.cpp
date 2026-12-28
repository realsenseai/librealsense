// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-model.h"
#include "device-model.h"
#include "output-model.h"
#include "viewer.h"
#include "ux-window.h"

#include <realsense_imgui.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>

namespace rs2
{
    static size_t const MAX_GRAPH_POINTS = 600;

    struct health_model::shared_state
    {
        mutable std::mutex mutex;
        std::deque< std::pair< double, float > > temperatures;  // camera time in seconds, degrees Celsius
        unsigned lost_items = 0;
        unsigned lost_reports = 0;
        std::map< int, std::chrono::steady_clock::time_point > last_arrivals;  // by channel
        std::atomic< bool > can_parse_logs{ false };
    };

    namespace
    {
        class temperature_dashboard : public stream_dashboard
        {
        public:
            using reader = std::function< std::deque< std::pair< double, float > >() >;

            temperature_dashboard( std::string name, reader read )
                : stream_dashboard( std::move( name ), 1 )
                , _read( std::move( read ) )
            {
            }

            void process_frame( frame ) override {}

            void draw( ux_window & win, rect r ) override
            {
                auto const points = _read();
                for( auto const & point : points )
                    add_point( float( point.first - points.back().first ), point.second );  // seconds before the last one
                float const top = ImGui::GetCursorPosY();
                draw_dashboard( win, r );
                ImGui::SetCursorPosY( top + r.h );  // for the next dashboard
            }

        private:
            reader _read;
        };

        void draw_title( const char * title, const char * tooltip )
        {
            ImGui::Text( "%s", title );
            ImGui::SameLine();
            ImGui::TextDisabled( "(?)" );
            if( ImGui::IsItemHovered() )
                RsImGui::CustomTooltip( "%s", tooltip );
        }

        // Returns whether the choice changed
        bool draw_choices( const std::string & id, std::vector< std::pair< const char *, int > > const & choices, int & value )
        {
            int const previous = value;
            for( auto const & choice : choices )
            {
                std::string const label = rsutils::string::from() << choice.first << "##" << id;
                ImGui::RadioButton( label.c_str(), &value, choice.second );
                if( &choice != &choices.back() )
                    ImGui::SameLine();
            }
            return value != previous;
        }
    }

    static health_sensor find_health_sensor( const device & dev )
    {
        for( auto && s : dev.query_sensors() )
            if( s.is< health_sensor >() )
                return s;
        return sensor();
    }

    health_model::health_model( const device & dev, viewer_model & viewer )
        : _dev( dev )
        , _sensor( find_health_sensor( dev ) )
        , _is_playback( dev.is< playback >() )
        , _serial( get_device_name( dev ).second )
        , _shown_errors( viewer.health_errors )
        , _state( std::make_shared< shared_state >() )
        , _channels{ { RS2_HEALTH_CHANNEL_ERRORS, "Errors", "Every error the camera detects, in the Output window",
                       RS2_OPTION_HEALTH_ERRORS_PERIOD, true, false },
                     { RS2_HEALTH_CHANNEL_LOGS, "FW Logs",
                       "FW logs, in the Output window. Not every FW sends them, and turning them into text takes the Hardware "
                       "Logger XML file that the Viewer's settings point to", RS2_OPTION_HEALTH_LOGS_PERIOD, _is_playback, false },
                     { RS2_HEALTH_CHANNEL_TEMPERATURES, "Temperature", "Temperature of the camera's processor",
                       RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, true, false } }
        , _severity( RS2_LOG_SEVERITY_WARN )
        , _period_ms( 1000 )
    {
        if( ! _sensor )
        {
            _channels.clear();
            return;
        }
        for( auto && profile : _sensor.get_stream_profiles() )
            for( auto & c : _channels )
                if( profile.stream_index() == c.id )
                    c.profile = profile;
        _channels.erase( std::remove_if( _channels.begin(), _channels.end(), []( channel const & c ) { return ! c.profile; } ),
                         _channels.end() );
    }

    health_model::~health_model()
    {
        if( auto graph = _graph.lock() )
            graph->close();
        try
        {
            switch_off();
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "Health sensor was not stopped: " << e.what() );  // e.g. the device was disconnected
        }
    }

    void health_model::start( channel & c, viewer_model & viewer )
    {
        if( c.started )
            return;
        if( c.id == RS2_HEALTH_CHANNEL_LOGS )
        {
            _state->can_parse_logs = false;
            try
            {
                if( auto logger = _dev.as< firmware_logger >() )
                    _state->can_parse_logs = viewer.not_model->output.init_log_parser( logger );
            }
            catch( std::exception const & e )
            {
                viewer.not_model->add_log( e.what(), RS2_LOG_SEVERITY_WARN );
            }
        }
        {
            std::lock_guard< std::mutex > lock( _state->mutex );
            _state->last_arrivals[c.id] = std::chrono::steady_clock::now();
        }
        bool const is_first = std::none_of( _channels.begin(), _channels.end(), []( channel const & c ) { return c.started; } );
        _sensor.open( c.profile );
        if( is_first )
        {
            // On an SDK thread. It holds no device, which would keep it from closing.
            std::weak_ptr< rs2_device > const weak_device = _dev.get();
            auto on_frame = [state = _state, shown_errors = _shown_errors, serial = _serial, not_model = viewer.not_model, weak_device]( frame f )
            {
                health_frame const health( f );
                auto const channel = health.get_channel();
                auto const errors = health.get_errors();
                auto const logs = health.get_logs();
                {
                    std::lock_guard< std::mutex > lock( state->mutex );
                    state->last_arrivals[channel] = std::chrono::steady_clock::now();
                    state->lost_items += health.get_lost_items();
                    state->lost_reports += health.get_lost_reports();
                    float celsius;
                    if( health.get_temperature( RS2_HEALTH_TEMPERATURE_SOC, celsius ) )
                    {
                        // A file that is played again, or a seek
                        if( ! state->temperatures.empty() && health.get_timestamp() / 1000 < state->temperatures.back().first )
                            state->temperatures.clear();
                        state->temperatures.emplace_back( health.get_timestamp() / 1000, celsius );
                        if( state->temperatures.size() > MAX_GRAPH_POINTS )
                            state->temperatures.pop_front();
                    }
                }
                for( auto const & error : errors )
                {
                    std::string const line = rsutils::string::from() << "Health: Error " << error.code << ": " << error.description;
                    if( shown_errors->add( serial, error.description ) )  // a pop-up, and a line
                        not_model->add_notification( { line + '\n', RS2_LOG_SEVERITY_ERROR, RS2_NOTIFICATION_CATEGORY_HARDWARE_ERROR } );
                    else
                        not_model->add_log( line, RS2_LOG_SEVERITY_ERROR );
                }
                if( ! logs.empty() )
                    if( auto dev = weak_device.lock() )
                        not_model->output.add_firmware_logs( device( dev ), logs, state->can_parse_logs );
            };
            try
            {
                _sensor.start( on_frame );
            }
            catch( ... )
            {
                _sensor.close();
                throw;
            }
        }
        if( c.id == RS2_HEALTH_CHANNEL_TEMPERATURES )
            _graph_requested = true;
        c.started = true;
    }

    void health_model::stop( channel & c )
    {
        if( ! c.started )
            return;
        c.started = false;
        _sensor.close( { c.profile } );  // the last one stops the sensor
        std::lock_guard< std::mutex > lock( _state->mutex );
        if( c.id == RS2_HEALTH_CHANNEL_TEMPERATURES )
            _state->temperatures.clear();
    }

    void health_model::switch_on( viewer_model & viewer )
    {
        {
            std::lock_guard< std::mutex > lock( _state->mutex );
            _state->lost_items = _state->lost_reports = 0;
        }
        _shown_errors->clear( _serial );
        int count = 0;
        try
        {
            for( auto & c : _channels )
                if( c.ticked )
                {
                    start( c, viewer );
                    ++count;
                }
        }
        catch( not_implemented_error const & e )
        {
            switch_off();
            _unavailable = e.what();
            return;
        }
        catch( ... )
        {
            switch_off();
            throw;
        }
        _on = true;
        viewer.not_model->add_log( rsutils::string::from() << "Health: Reports active on " << count << ( count == 1 ? " channel" : " channels" ) );
    }

    void health_model::play( viewer_model & viewer )
    {
        if( ! supported() || ! _is_playback )
            return;
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        if( ! _on )
            return switch_on( viewer );
        // The end of the file stopped the sensor, and left it open. The errors were shown already.
        for( auto & c : _channels )
            stop( c );
        for( auto & c : _channels )
            if( c.ticked )
                start( c, viewer );
    }

    void health_model::on_playback_stopped()
    {
        if( ! supported() )
            return;
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        switch_off();
    }

    void health_model::switch_off()
    {
        _on = false;
        for( auto & c : _channels )
            stop( c );
        _shown_errors->clear( _serial );
    }

    bool health_model::is_overdue( channel const & c ) const
    {
        if( _is_playback )
            return false;
        std::lock_guard< std::mutex > lock( _state->mutex );
        return std::chrono::steady_clock::now() - _state->last_arrivals[c.id] > std::chrono::milliseconds( 2 * _period_ms + 1000 );
    }

    const char * health_model::status() const
    {
        if( ! _unavailable.empty() )
            return "not available";
        return std::any_of( _channels.begin(), _channels.end(), [this]( channel const & c ) { return c.started && is_overdue( c ); } )
                 ? "no reports" : "";
    }

    void health_model::show_graph( viewer_model & viewer )
    {
        if( ! _graph.expired() )
            return;
        auto graph = std::make_shared< temperature_dashboard >( "SoC Temperature - " + _serial,
                                                                [state = _state]
                                                                {
                                                                    std::lock_guard< std::mutex > lock( state->mutex );
                                                                    return state->temperatures;
                                                                } );
        _graph = graph;
        viewer.not_model->output.add_dashboard( graph );
    }

    void health_model::draw_switch( ux_window & window, viewer_model & viewer, const std::string & id, float right, float y,
                                    std::string & error_message )
    {
        RsImGui_ScopePushFont( window.get_font() );

        std::string const text = status();
        if( ! text.empty() )
        {
            ImGui::SetCursorPos( { right - 8 - ImGui::CalcTextSize( text.c_str() ).x, y + 3 } );
            ImGui::TextColored( yellow, "%s", text.c_str() );
            if( ImGui::IsItemHovered() )
                RsImGui::CustomTooltip( "%s", ! _unavailable.empty() ? _unavailable.c_str()
                                            : "The camera's health reports are overdue. Over GMSL it has no room for them while its "
                                              "video streams run at different rates" );
        }

        ImGui::SetCursorPos( { right, y } );
        RsImGui_ScopePushStyleColor( ImGuiCol_Button, sensor_bg );
        RsImGui_ScopePushStyleColor( ImGuiCol_ButtonHovered, sensor_bg );
        RsImGui_ScopePushStyleColor( ImGuiCol_ButtonActive, sensor_bg );
        ImVec4 const color = _on ? light_blue : redish;
        RsImGui_ScopePushStyleColor( ImGuiCol_Text, color );
        RsImGui_ScopePushStyleColor( ImGuiCol_TextSelectedBg, color + 0.1f );
        std::string const label = rsutils::string::from() << ( _on ? textual_icons::toggle_on : textual_icons::toggle_off )
                                                          << ( _on ? "   on  " : "   off " ) << id << ",health";
        bool const none_ticked = ! _on && std::none_of( _channels.begin(), _channels.end(), []( channel const & c ) { return c.ticked; } );
        bool const disabled = none_ticked || ! _unavailable.empty();
        ImGui::BeginDisabled( disabled );
        float const font_size = float( window.get_font_size() );
        bool const clicked = ImGui::Button( label.c_str(), { font_size * 3, font_size } );
        ImGui::EndDisabled();
        if( clicked )
        {
            try
            {
                std::lock_guard< std::recursive_mutex > lock( _mutex );
                _on ? switch_off() : switch_on( viewer );
            }
            catch( error const & e )
            {
                error_message = error_to_string( e );
            }
        }
        if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
        {
            if( ! disabled )
                window.link_hovered();
            RsImGui::CustomTooltip( "%s", none_ticked ? "No health channel selected"
                                          : ! _unavailable.empty() ? _unavailable.c_str()
                                          : _on ? "Stop the camera's health reports" : "Start the camera's health reports" );
        }
    }

    void health_model::draw_channels( viewer_model & viewer, const std::string & id )
    {
        for( auto & c : _channels )
        {
            std::string const label = rsutils::string::from() << c.name << "##" << id << ",health";
            if( ImGui::Checkbox( label.c_str(), &c.ticked ) && _on )
            {
                try
                {
                    c.ticked ? start( c, viewer ) : stop( c );
                }
                catch( ... )
                {
                    c.ticked = c.started;
                    throw;
                }
                _on = std::any_of( _channels.begin(), _channels.end(), []( channel const & c ) { return c.started; } );
            }
            ImGui::SameLine();
            ImGui::TextDisabled( "(?)" );
            if( ImGui::IsItemHovered() )
                RsImGui::CustomTooltip( "%s", c.tooltip );
        }
    }

    void health_model::draw_severity( const std::string & id )
    {
        draw_title( "Minimum Severity:", "FW logs below it are not sent" );
        int severity = _severity;
        if( draw_choices( id + ",health_severity",
                          { { "Info", RS2_LOG_SEVERITY_INFO }, { "Warning", RS2_LOG_SEVERITY_WARN },
                            { "Error", RS2_LOG_SEVERITY_ERROR }, { "Fatal", RS2_LOG_SEVERITY_FATAL } },
                          severity ) )
        {
            _sensor.set_option( RS2_OPTION_HEALTH_LOG_SEVERITY, float( severity ) );
            _severity = severity;
        }
    }

    void health_model::draw_period( const std::string & id )
    {
        draw_title( "Report Period:", "Time between reports. New errors do not wait for it" );
        int period = _period_ms;
        if( draw_choices( id + ",health_period", { { "0.1 s", 100 }, { "1 s", 1000 }, { "10 s", 10000 }, { "60 s", 60000 } }, period ) )
        {
            for( auto & c : _channels )
                _sensor.set_option( c.period, float( period ) );
            _period_ms = period;
        }
    }

    void health_model::draw_temperature( float right )
    {
        draw_title( "SoC Temperature:", "Temperature of the camera's processor, in degrees Celsius" );
        float celsius = 0;
        bool known = false;
        {
            std::lock_guard< std::mutex > lock( _state->mutex );
            known = ! _state->temperatures.empty();
            if( known )
                celsius = _state->temperatures.back().second;
        }
        std::string const text = known ? std::string( rsutils::string::from() << celsius ) : "-";
        ImGui::ProgressBar( celsius / 100, { right - ImGui::GetCursorPosX(), 20 }, text.c_str() );
    }

    void health_model::draw_lost()
    {
        unsigned items, reports;
        {
            std::lock_guard< std::mutex > lock( _state->mutex );
            items = _state->lost_items;
            reports = _state->lost_reports;
        }
        ImGui::TextColored( items ? yellow : light_grey, "Lost Items: %u", items );
        if( ImGui::IsItemHovered() )
            RsImGui::CustomTooltip( "Errors and FW logs that the camera dropped" );
        ImGui::SameLine( 0, 20 );
        ImGui::TextColored( reports ? yellow : light_grey, "Lost Reports: %u", reports );
        if( ImGui::IsItemHovered() )
            RsImGui::CustomTooltip( "Reports that did not reach the computer" );
    }

    void health_model::draw( ux_window & window, viewer_model & viewer, const std::string & id, float windows_width,
                             std::vector< std::function< void() > > & draw_later, std::string & error_message )
    {
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        _shown_errors->set_active( _serial, std::any_of( _channels.begin(), _channels.end(),
                                                         [this]( channel const & c )
                                                         { return c.id == RS2_HEALTH_CHANNEL_ERRORS && c.started && ! is_overdue( c ); } ) );

        if( _graph_requested )
            show_graph( viewer );
        _graph_requested = false;

        float const y = ImGui::GetCursorPosY();
        draw_later.push_back( [this, &window, &viewer, id, windows_width, y, &error_message]
                              { draw_switch( window, viewer, id, windows_width - 60, y + 7, error_message ); } );

        ImGui::PushStyleColor( ImGuiCol_Header, sensor_bg );
        ImGui::PushStyleColor( ImGuiCol_HeaderActive, sensor_bg );
        ImGui::PushStyleColor( ImGuiCol_HeaderHovered, sensor_bg );
        ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, { 10, 10 } );
        ImGui::PushStyleVar( ImGuiStyleVar_ItemInnerSpacing, { 0, 0 } );
        ImGui::AlignTextToFramePadding();
        bool const is_open = ImGui::TreeNodeEx( ( "Health Monitor##" + id ).c_str() );
        ImGui::PopStyleVar( 2 );
        if( is_open )
        {
            ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, { 2, 2 } );
            try
            {
                draw_channels( viewer, id );
                if( ! _is_playback )
                {
                    draw_severity( id );
                    draw_period( id );
                }
                draw_temperature( windows_width - 41 );
                draw_lost();
            }
            catch( error const & e )
            {
                error_message = error_to_string( e );
            }
            ImGui::PopStyleVar();
            ImGui::TreePop();
        }
        ImGui::PopStyleColor( 3 );
        ImGui::SetCursorPosY( ImGui::GetCursorPosY() + 2 );
    }
}
