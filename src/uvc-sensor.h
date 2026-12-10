// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.

#pragma once

#include "sensor.h"
#include "platform/uvc-device.h"

#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <vector>


namespace librealsense {


class stream_profile_base;


class uvc_sensor : public raw_sensor_base
{
    typedef raw_sensor_base super;

public:
    explicit uvc_sensor( std::string const & name,
                         std::shared_ptr< platform::uvc_device > uvc_device,
                         std::unique_ptr< frame_timestamp_reader > timestamp_reader,
                         device * dev );
    virtual ~uvc_sensor() override;

    void open( const stream_profiles & requests ) override;
    void close() override;
    void close_streams( const stream_profiles & profiles ) override;
    void start( rs2_frame_callback_sptr callback ) override;
    void stop() override;
    void register_xu( platform::extension_unit xu );
    void register_pu( rs2_option id );

    virtual void prepare_for_bulk_operation() override;
    virtual void finished_bulk_operation() override;

    // Lets the owning device override the SDK stream type/index derived for a raw backend profile.
    // Needed when several pins expose identical {w,h,fps,format} and must become distinct SDK streams.
    // The resolver receives the full backend profile list (so it can classify a pin by its companion formats),
    // the profile being resolved, and the logical type/indexes/rate to adjust. Several indexes make a multiplexed pin.
    // Set a nonzero backend rate to zero to omit a profile whose logical rate cannot be determined.
    using stream_id_resolver = std::function< void( const std::vector< platform::stream_profile > & all_profiles,
                                                     const platform::stream_profile & profile,
                                                     rs2_stream & type,
                                                     std::vector< int > & indexes,
                                                     uint32_t & logical_fps ) >;
    void set_stream_id_resolver( stream_id_resolver resolver ) { _stream_id_resolver = std::move( resolver ); }

    // A multiplexed pin is enumerated once per stream it carries and opened once for all of them. The resolver
    // sets the stream index of each captured frame (from its metadata), or returns false to drop the frame. It is
    // called only for multiplexed pins (several indexes from the stream-id resolver), never for ordinary pins.
    using frame_stream_resolver = std::function< bool( const frame_interface * frame, int & index ) >;
    void set_frame_stream_resolver( frame_stream_resolver resolver, bool require_vendor_metadata = false )
    {
        _frame_stream_resolver = std::move( resolver );
        _require_muxed_metadata = require_vendor_metadata;
    }

    // For a transport profile that can carry more than one stream type: gets the profile's type and returns the type
    // its frames carry now, which picks the class they are allocated as.
    using frame_type_resolver = std::function< rs2_stream( rs2_stream type ) >;
    void set_frame_type_resolver( frame_type_resolver resolver ) { _frame_type_resolver = std::move( resolver ); }

    // Opt in to a per-stream software frame number for color, for devices whose color pins share one
    // hardware frame counter (D401 GMSL dual-RGB). Off by default: it makes get_frame_number() count
    // 1,2,3... so counter-gap frame-drop detection no longer works and the value no longer matches
    // RS2_FRAME_METADATA_FRAME_COUNTER, which still reports the raw hardware counter.
    void enable_software_color_frame_numbers() { _sw_color_frame_numbers = true; }

    // Lets open() add streams to an open or streaming sensor, and close_streams() remove some of them. Needs a
    // device that opens and streams each pin on its own (multi_pins_uvc_device)
    void enable_incremental_streams();

    std::vector< platform::stream_profile > get_configuration() const { return _internal_config; }
    std::shared_ptr< platform::uvc_device > get_uvc_device() { return _device; }
    platform::usb_spec get_usb_specification() const { return _device->get_usb_specification(); }
    std::string get_device_path() const { return _device->get_device_location(); }

    template< class T >
    auto invoke_powered( T action ) -> decltype( action( *static_cast< platform::uvc_device * >( nullptr ) ) )
    {
        power on( std::dynamic_pointer_cast< uvc_sensor >( shared_from_this() ) );
        return action( *_device );
    }

    template< class T >
    auto invoke_if_closed( T action ) -> decltype( action() )
    {
        // Actions run under _configure_lock and must preserve the open/close lock order;
        // invoke_powered acquires _power_lock second.
        std::lock_guard< std::mutex > lock( _configure_lock );
        if( _is_opened )
            throw wrong_api_call_sequence_exception( "Operation is not allowed while the UVC sensor is open" );
        return action();
    }

    
    void power_for_duration( std::chrono::steady_clock::duration timeout = std::chrono::milliseconds( 500 ) )
    {
        acquire_power();
        std::weak_ptr< uvc_sensor > weak = std::dynamic_pointer_cast< uvc_sensor >( shared_from_this() );
        std::thread release_power_thread( [weak, timeout]()
        {
            std::this_thread::sleep_for( timeout );
            if( auto strong = weak.lock() )
                strong->release_power();
        } );
        release_power_thread.detach();
    }

protected:
    stream_profiles init_stream_profiles() override;
    void verify_supported_requests( const stream_profiles & requests ) const;
    frame_stream_resolver multiplexed_pin_resolver( const stream_profile_base & profile ) const;

private:
    void acquire_power();
    void release_power();
    void reset_streaming();
    void drain_zero_copy_frames( const std::vector< platform::stream_profile > & pins );
    void update_per_stream_color_fn( const stream_profiles & streams );
    std::atomic<int64_t> _gyro_counter;
    std::atomic<int64_t> _accel_counter;
    bool _sw_color_frame_numbers = false;  // see enable_software_color_frame_numbers()
    std::atomic< bool > _per_stream_color_fn{ false };  // see update_per_stream_color_fn()


    struct power
    {
        explicit power( std::weak_ptr< uvc_sensor > owner )
            : _owner( owner )
        {
            auto strong = _owner.lock();
            if( strong )
            {
                strong->acquire_power();
            }
        }

        ~power()
        {
            if( auto strong = _owner.lock() )
            {
                try
                {
                    strong->release_power();
                }
                catch( ... )
                {
                }
            }
        }

    private:
        std::weak_ptr< uvc_sensor > _owner;
    };

    std::shared_ptr< platform::uvc_device > _device;
    stream_id_resolver _stream_id_resolver;
    frame_stream_resolver _frame_stream_resolver;
    frame_type_resolver _frame_type_resolver;
    bool _require_muxed_metadata = false;
    std::set< uint32_t > _multiplexed_pins;  // pins the stream-id resolver gave several indexes
    std::vector< platform::stream_profile > _internal_config;
    std::atomic< int > _user_count;
    std::mutex _power_lock;
    std::mutex _configure_lock;
    std::vector< platform::extension_unit > _xus;
    std::unique_ptr< power > _power;
    std::unique_ptr< frame_timestamp_reader > _timestamp_reader;
    // Per-pin in-flight zero-copy frame counters (shared with each capture callback). close()
    // drains these before the backend frees its buffers, so a held zero-copy frame is never left
    // pointing at unmapped memory. Only used on zero-copy builds; no-op otherwise.
    std::map< uint32_t, std::shared_ptr< std::atomic< int > > > _zc_inflight;
};


// Helper function that should be used when multiple FW calls needs to be made.
// This function change the USB power to D0 (Operational) using the invoke_power function
// activate the received function and power down the state to D3 (Idle)
//
template< class T >
auto group_multiple_fw_calls( synthetic_sensor & s, T action ) -> decltype( action() )
{
    auto & us = dynamic_cast< uvc_sensor & >( *s.get_raw_sensor() );

    return us.invoke_powered( [&]( platform::uvc_device & dev ) { return action(); } );
}


}  // namespace librealsense
