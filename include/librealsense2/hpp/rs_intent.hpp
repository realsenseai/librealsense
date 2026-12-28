// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#ifndef LIBREALSENSE_RS2_INTENT_HPP
#define LIBREALSENSE_RS2_INTENT_HPP

#include "rs_types.hpp"
#include "rs_device.hpp"
#include "../h/rs_intent.h"

namespace rs2
{
    /**
     * \brief Device that takes a Global Intent: the streams and bound-control values it will be used with.
     * The Intent is set, replaced or cleared only while no stream of the device runs, and is shared by every application
     * using the device. While set, only declared streams open and bound controls cannot be written while streaming.
     * A pipeline started with config::set_as_intent( true ) sets an Intent of its streams and clears it on stop.
     * See doc/intent.md for every field of the JSON, the rules and the errors, with examples.
     */
    class intent_device : public device
    {
    public:
        intent_device() : device() {}

        intent_device( device d ) : device( d.get() )
        {
            rs2_error * e = nullptr;
            if( ! rs2_is_device_extendable_to( _dev.get(), RS2_EXTENSION_INTENT_DEVICE, &e ) || e )
                _dev.reset();
            error::handle( e );
        }

        /**
         * Declare the Intent. Streams not listed are disabled; bound controls not listed keep their current values.
         * No control value is changed. E.g.:
         * \code{.json}
         * { "sensors": [
         *     { "sensor": "Stereo Module",
         *       "streams":  [ { "stream": "Depth", "output_format": "Z16", "width": 640, "height": 480, "fps": 30 } ],
         *       "controls": [ { "option": "Emitter On Off", "value": false } ] } ] }
         * \endcode
         * Every field, including the optional "index", "state" and "wire_format" of a stream, is described at
         * rs2_set_intent and in doc/intent.md. get_intent() returns the same form.
         */
        void set_intent( const std::string & json ) const
        {
            rs2_error * e = nullptr;
            rs2_set_intent( _dev.get(), json.c_str(), &e );
            error::handle( e );
        }

        // Check the Intent JSON, device side included, without storing it. The error, as in set_intent(), may name the
        // declared entry at fault as "Intent sensors[S].streams[N]" or "Intent sensors[S].controls[N]", S and N being its
        // indexes in the input JSON
        void validate_intent( const std::string & json ) const
        {
            rs2_error * e = nullptr;
            rs2_validate_intent( _dev.get(), json.c_str(), &e );
            error::handle( e );
        }

        void clear_intent() const
        {
            rs2_error * e = nullptr;
            rs2_clear_intent( _dev.get(), &e );
            error::handle( e );
        }

        // Whether an Intent is set, by any application
        bool is_intent_set() const
        {
            rs2_error * e = nullptr;
            bool set = rs2_is_intent_set( _dev.get(), &e ) != 0;
            error::handle( e );
            return set;
        }

        // Whether any stream of the device runs, by any application; the Intent is set or cleared only when none does
        bool is_streaming() const
        {
            rs2_error * e = nullptr;
            bool streaming = rs2_is_intent_device_streaming( _dev.get(), &e ) != 0;
            error::handle( e );
            return streaming;
        }

        // The Intent set on the device, in the JSON form of set_intent(): the enabled streams, each with its "wire_format",
        // and every bound control. With no Intent set, no streams and the controls' current values
        std::string get_intent() const
        {
            rs2_error * e = nullptr;
            std::shared_ptr< const rs2_raw_data_buffer > buffer( rs2_get_intent( _dev.get(), &e ), rs2_delete_raw_data );
            error::handle( e );
            auto size = rs2_get_raw_data_size( buffer.get(), &e );
            error::handle( e );
            auto start = rs2_get_raw_data( buffer.get(), &e );
            error::handle( e );
            return std::string( start, start + size );
        }
    };
}
#endif
