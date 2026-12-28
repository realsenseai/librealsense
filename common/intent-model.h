// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>
#include <rsutils/json.h>
#include <rsutils/time/periodic-timer.h>

#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace rs2
{
    class ux_window;
    class viewer_model;
    class device_model;
    class subdevice_model;

    // The device's Global Intent: whether one is set, read in the background, and the window that declares, applies
    // and clears it. The window offers the device's profiles; the device decides what it accepts.
    class intent_model
    {
    public:
        explicit intent_model( const device & dev );
        ~intent_model();  // clears the Intent this Viewer set, if nothing streams

        bool supported() const { return _supported; }
        // The first background read has answered: the panel's "Intent:" line no longer appears or disappears
        bool settled() const { return _supported || ! _probing; }
        bool is_set() const { return _set; }
        bool declares( int unique_id ) const;
        std::vector< stream_profile > declared_profiles( const subdevice_model & sub, bool ticked_only = false ) const;

        void update( device_model & model, viewer_model & viewer );  // takes in the background reads; call every frame
        void open_window() { _open_requested = true; }
        // True when Apply & Start asks to start the streams
        bool draw_window( ux_window & window, device_model & model, std::string & error_message );

    private:
        struct reading
        {
            int generation = 0;
            bool set = false;
            bool streaming = false;
            std::string json;       // get_intent(), read while set or while the window is open
            std::vector< int > now; // the bound controls' current values, while the window is open
        };
        struct stream_row
        {
            std::shared_ptr< subdevice_model > sub;
            std::vector< stream_profile > profiles;  // of this stream
            std::string name;                        // as the SDK names it, e.g. "Infrared 1"
            stream_profile selected;
            std::vector< std::string > wires;  // the formats the selected profile can be sent in, the default first
            const rs2_stream_profile * wires_of = nullptr;  // the profile they are of
            std::string wire;                  // the one chosen; empty for the default
            bool declared = false;
            bool named_by_error = false;
        };
        struct control_row
        {
            std::string sensor, name;
            bool composite = false;
            std::function< int() > read;
            std::function< void( int ) > write;
            std::vector< int > values;  // empty: any integer
            std::vector< std::string > labels;
            int def = 0, required = 0, now = 0;
            bool now_known = false;
            bool named_by_error = false;
        };

        void take( const reading & r, device_model & model, viewer_model & viewer );
        void set_declared( device_model & model );  // _declared from _json
        void build_rows( device_model & model );
        void open( device_model & model );
        void declare( const std::vector< stream_profile > & profiles );  // these and no other stream
        void fill_from_selection( device_model & model );
        void fill_from_intent();
        void fill_defaults();
        rsutils::json entry( const stream_row & row ) const;  // the row's stream entry of to_json()
        std::string to_json() const;
        void report( const std::string & text, bool error );
        void apply( device_model & model );
        void draw_stream_row( stream_row & row );
        void draw_control_row( control_row & row );
        void draw_rows();
        bool draw_actions( device_model & model, bool busy );

        intent_device _dev;
        bool _supported = false;
        bool _probing = true;  // until the device answers whether it takes an Intent
        bool _set = false;
        bool _streaming = false;
        std::string _json;     // the last get_intent()
        std::string _own;      // get_intent() after this Viewer set it; empty if it did not
        std::vector< stream_profile > _declared;  // the streams of the Intent set
        int _generation = 0;   // a read started before this Viewer's last write is stale
        std::future< reading > _read;
        rsutils::time::periodic_timer _poll{ std::chrono::seconds( 1 ) };

        bool _open_requested = false;
        bool _window_open = false;
        std::vector< stream_row > _streams;
        std::vector< control_row > _controls;
        std::string _message;
        bool _message_error = false;
    };
}
