// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/core/sensor-configuration-guard.h>
#include <src/sensor.h>
#include <src/option.h>
#include <src/types.h>

#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <set>

namespace librealsense
{
    // Host-only opens are not a new firmware protocol. Reserve them locally,
    // and re-read the source before start to detect changes by another client.
    class d500_rgb_session : public sensor_configuration_guard,
                             public std::enable_shared_from_this< d500_rgb_session >
    {
        struct lease
        {
            std::shared_ptr< d500_rgb_session > owner;
            sensor_base * sensor;
            bool armed = false;
            ~lease()
            {
                if( ! armed )
                    return;
                std::lock_guard< std::mutex > lock( owner->_mutex );
                if( ! sensor->is_opened() )
                    owner->_opened.erase( sensor );
                --owner->_in_flight;
                if( owner->_opened.empty() && ! owner->_in_flight )
                    owner->_snapshot_valid = false;
            }
        };

    public:
        void set_source( std::shared_ptr< option > source ) { _source = std::move( source ); }
        void set_source_changed( std::function< void() > callback ) { _source_changed = std::move( callback ); }
        bool busy( bool configuration ) const
        {
            std::lock_guard< std::mutex > lock( _mutex );
            return _changing || _in_flight || ! _opened.empty() || ( ! configuration && _pending_reset );
        }

        std::shared_ptr< void > acquire( sensor_base & sensor, bool check_configuration ) override
        {
            auto token = std::make_shared< lease >();
            token->owner = shared_from_this();
            token->sensor = &sensor;
            std::lock_guard< std::mutex > lock( _mutex );
            if( _changing || ( check_configuration && _pending_reset ) )
                throw wrong_api_call_sequence_exception( "Prototype configuration requires idle sensors and reset" );
            if( check_configuration && _source )
            {
                float const current = _source->query();
                if( _snapshot_valid && current != _snapshot )
                    throw wrong_api_call_sequence_exception(
                        "Perception RGB Source changed after open; close all sensors and reopen" );
                if( ( ! _snapshot_valid || current != _snapshot ) && _source_changed )
                    _source_changed();
                _snapshot = current;
                _snapshot_valid = true;
            }
            // Allocate the entry before admitting transport work. Completion only
            // erases entries and cannot allocate from a lease destructor.
            _opened.insert( &sensor );
            ++_in_flight;
            token->armed = true;
            return token;
        }

        void verify_after_open() override
        {
            std::lock_guard< std::mutex > lock( _mutex );
            if( _snapshot_valid && _source && _source->query() != _snapshot )
                throw wrong_api_call_sequence_exception(
                    "Perception RGB Source changed during open; close all sensors and reopen" );
        }

        void configure( std::function< void() > write, bool configuration, float requested, float active )
        {
            {
                std::lock_guard< std::mutex > lock( _mutex );
                if( _changing || _in_flight || ! _opened.empty() || ( ! configuration && _pending_reset ) )
                    throw wrong_api_call_sequence_exception(
                        "Close all sensors before changing Prototype configuration or Perception RGB Source" );
                _changing = true;
            }
            // Never hold the session mutex across a write/readback or transport cleanup.
            try
            {
                write();
            }
            catch( ... )
            {
                std::lock_guard< std::mutex > lock( _mutex );
                _changing = false;
                // A failed SET/readback may have changed persistent configuration.
                if( configuration )
                    _pending_reset = true;
                throw;
            }
            std::lock_guard< std::mutex > lock( _mutex );
            _changing = false;
            _snapshot_valid = false;
            if( configuration )
                _pending_reset = requested != active;
        }

    private:
        mutable std::mutex _mutex;
        std::set< sensor_base * > _opened;
        size_t _in_flight = 0;
        bool _changing = false;
        bool _pending_reset = false;
        bool _snapshot_valid = false;
        float _snapshot = 0.f;
        std::shared_ptr< option > _source;
        std::function< void() > _source_changed;
    };

    class d500_preconfiguration_option : public proxy_option, public observable_option
    {
    public:
        d500_preconfiguration_option( std::shared_ptr< option > control,
                                      std::shared_ptr< d500_rgb_session > session,
                                      bool writable, bool configuration, float active = 0.f )
            : proxy_option( std::move( control ) )
            , _session( std::move( session ) )
            , _writable( writable )
            , _configuration( configuration )
            , _active( active )
        {
        }

        bool is_read_only() const override { return ! _writable || _session->busy( _configuration ); }
        void set( float value ) override
        {
            auto const range = get_range();
            if( ! _writable || ! std::isfinite( value ) || value != std::floor( value )
                || value < range.min || value > range.max )
                throw invalid_value_exception( "Unsupported Prototype configuration/source value" );
            _session->configure(
                [this, value]
                {
                    _proxy->set( value );
                    if( _proxy->query() != value )
                        throw invalid_value_exception( "Prototype configuration/source readback mismatch" );
                },
                _configuration, value, _active );
            _recording_function( *this );
            notify( value );
        }

    private:
        std::shared_ptr< d500_rgb_session > _session;
        bool _writable;
        bool _configuration;
        float _active;
    };
}
