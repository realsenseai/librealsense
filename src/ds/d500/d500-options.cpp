// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023 RealSense, Inc. All Rights Reserved.


#include "d500-options.h"
#include "d500-private.h"
#include <src/hid-sensor.h>

namespace librealsense
{
    d500_mipi_imu_sensitivity_option::d500_mipi_imu_sensitivity_option( const std::weak_ptr< uvc_sensor > & ep,
                                                                        rs2_option id )
        : uvc_pu_option( ep, id )
        , _is_accel( id == RS2_OPTION_ACCEL_SENSITIVITY )
    {
    }

    void d500_mipi_imu_sensitivity_option::set( float value )
    {
        auto sensor = _ep.lock();
        if( ! sensor )
            throw invalid_value_exception( "MIPI IMU sensor is not alive for setting" );
        (void)get_value_description( value );
        sensor->invoke_if_closed( [this, value]() { uvc_pu_option::set( value ); } );
    }

    bool d500_mipi_imu_sensitivity_option::is_read_only() const
    {
        if( auto sensor = _ep.lock() )
            return sensor->is_opened();
        return false;
    }

    const char * d500_mipi_imu_sensitivity_option::get_description() const
    {
        return _is_accel ? "accel sensitivity (dynamic range), selects the saturation point without changing the unit scale"
                         : "gyro sensitivity resolutions, lowers the dynamic range for a more accurate readings";
    }

    const char * d500_mipi_imu_sensitivity_option::get_value_description( float value ) const
    {
        return _is_accel ? get_accel_sensitivity_value_description( value ) : get_gyro_sensitivity_value_description( value );
    }

    d500_hid_accel_sensitivity_option::d500_hid_accel_sensitivity_option( const std::weak_ptr< hid_sensor > & sensor )
        : option_base( { 0.f, RS2_ACCEL_SENSITIVITY_COUNT - 1.f, 1.f, 0.f } )
        , _value( 0.f )
        , _sensor( sensor )
    {
        if( auto hid = _sensor.lock() )
            hid->set_default_imu_sensitivity( RS2_STREAM_ACCEL, _value );
    }

    void d500_hid_accel_sensitivity_option::set( float value )
    {
        auto sensor = _sensor.lock();
        if( ! sensor )
            throw invalid_value_exception( "Hid sensor is not alive for setting" );
        if( sensor->is_opened() )
            throw invalid_value_exception( "setting this option while the sensor is open is not allowed!" );
        if( ! is_valid( value ) )
            throw invalid_value_exception( "set(accel_sensitivity) failed! Invalid accel sensitivity request " + std::to_string( value ) );

        sensor->set_imu_sensitivity( RS2_STREAM_ACCEL, value );
        _value = value;
        _record_action( *this );
    }

    float d500_hid_accel_sensitivity_option::query() const
    {
        // Until the user sets a value, follow the FW (like DDS and GMSL do)
        if( auto sensor = _sensor.lock() )
            return sensor->query_imu_sensitivity( RS2_STREAM_ACCEL );
        return _value;
    }

    bool d500_hid_accel_sensitivity_option::is_read_only() const
    {
        if( auto sensor = _sensor.lock() )
            return sensor->is_opened();
        return false;
    }

    const char * d500_hid_accel_sensitivity_option::get_description() const
    {
        return "accel sensitivity (dynamic range), selects the saturation point without changing the unit scale";
    }

    const char * d500_hid_accel_sensitivity_option::get_value_description( float value ) const
    {
        return get_accel_sensitivity_value_description( value );
    }

    rgb_tnr_option::rgb_tnr_option(std::shared_ptr<hw_monitor> hwm, const std::weak_ptr< sensor_base > & ep)
        : _hwm(hwm), _sensor(ep)
    {
        _range = [this]()
        {
            return option_range{ 0, 1, 1, 0 };
        };
    }

    void rgb_tnr_option::set(float value)
    {
        auto strong_sensor = _sensor.lock();
        if( ! strong_sensor )
            throw std::runtime_error( "Cannot set option as sensor is not alive" );

        if (strong_sensor->is_streaming())
            throw std::runtime_error("Cannot change RGB TNR option while streaming!");

        command cmd(ds::RGB_TNR);
        cmd.param1 = SET_TNR_STATE;
        cmd.param2 = static_cast<int>(value);

        _hwm->send(cmd);
        _record_action(*this);
    }

    float rgb_tnr_option::query() const
    {
        command cmd(ds::RGB_TNR);
        cmd.param1 = GET_TNR_STATE;

        auto res = _hwm->send(cmd);
        if (res.empty())
            throw invalid_value_exception("rgb_tnr_option::query result is empty!");

        return (res.front());
    }

    option_range rgb_tnr_option::get_range() const
    {
        return *_range;
    }

    temperature_option::temperature_option( std::shared_ptr< hw_monitor > hwm,
                                            temperature_component component,
                                            const char * description )
        : _hwm( hwm )
        , _component( component )
        , _description( description )
    {
        _range = [this]()
        {
            return option_range{ -127, 128, 1, 30 };
        };
    }

    float temperature_option::query() const
    {
        if (!is_enabled() || !_hwm)
            throw wrong_api_call_sequence_exception("error occurred in the temperature reading");

        float temperature = -1;
        try {
            command cmd(ds::fw_cmd::GTEMP, static_cast<int>(_component));
            auto res = _hwm->send(cmd);
            auto res_16 = reinterpret_cast<uint16_t*>(res.data());
            auto offset_for_component = static_cast<int>(_component) - 1;
            uint16_t result_for_component = res_16[offset_for_component];
            if (result_for_component == 0xffff)
                temperature = 0.f;
            else
            {
                // parsing the temperature result: 0xABCD:
                // whole number = 0xCD - int8_t, 
                // decimal part = 0xAB - uint8_t
                int8_t whole_number_part = static_cast<int8_t>(result_for_component >> 8 & 0xff);
                uint8_t decimal_part = static_cast<uint8_t>(result_for_component & 0x0ff);
                temperature = static_cast<float>(whole_number_part) + decimal_part / 256.f;
            }
        }
        catch (...)
        {
            throw wrong_api_call_sequence_exception("hw monitor command for reading temperature failed");
        }

        return temperature;
    }
    temperature_xu_option::temperature_xu_option(const std::weak_ptr<uvc_sensor>& ep, 
        platform::extension_unit xu, uint8_t id, 
        std::string description)
        : uvc_xu_option<int16_t>(ep, xu, id, description, false,
            // defining the parsing modifier, to be used on the calls for query and get_range methods
            [](const int16_t read_value) {
                return static_cast<float>(read_value) / 10.f;
            }) {}

    float temperature_xu_option::query() const
    {
        return uvc_xu_option<int16_t>::query();
    }

    void temperature_xu_option::set(float value)
    {
        readonly_option::set(value);
    }

    tracker_overlay_option::tracker_overlay_option( std::shared_ptr< hw_monitor > hwm )
        : option_base( option_range{ 0, 2, 1, 0 } )
        , _hwm( hwm )
    {
    }

    void tracker_overlay_option::set( float value )
    {
        auto hwm = _hwm.lock();
        if( ! hwm )
            throw camera_disconnected_exception( "Cannot set the tracker overlay: the device is gone" );
        hwm->send( command( ds::d500_fw_cmd::TRACKER_OVERLAY, SET_OVERLAY_STATE, int( value ) ) );
        _recording_function( *this );
    }

    float tracker_overlay_option::query() const
    {
        auto hwm = _hwm.lock();
        if( ! hwm )
            throw camera_disconnected_exception( "Cannot query the tracker overlay: the device is gone" );
        auto res = hwm->send( command( ds::d500_fw_cmd::TRACKER_OVERLAY, GET_OVERLAY_STATE ) );
        if( res.empty() )
            throw invalid_value_exception( "tracker overlay query returned no data" );
        return res.front();
    }

    d500_thermal_compensation_option::d500_thermal_compensation_option( std::shared_ptr< hw_monitor > hwm )
        : _hwm( hwm )
    {
    }

    void d500_thermal_compensation_option::set( float value )
    {
        if( auto hwm = _hwm.lock() )
        {
            int on_off = value > 0 ? 1 : 0; // 1 toggle on, 0 off
            int param1 = 5; // received from HKR team, probably means toggle
            try
            {
                command cmd( ds::d500_fw_cmd::HKR_THERMAL_COMPENSATION, param1, on_off );
                hwm->send( cmd );
                _value = value; // Currently no way to query actual value, save set value.
            }
            catch( ... )
            {
                throw wrong_api_call_sequence_exception( "hw monitor command for setting thermal compensation failed" );
            }
        }
    }

    dual_rgb_rectification_option::dual_rgb_rectification_option( std::shared_ptr< hw_monitor > hwm,
                                                                  const std::weak_ptr< sensor_base > & ep )
        : bool_option( false )
        , _hwm( hwm )
        , _sensor( ep )
    {
    }

    void dual_rgb_rectification_option::set( float value )
    {
        auto strong_sensor = _sensor.lock();
        if( ! strong_sensor )
            throw invalid_value_exception( "Cannot set option as sensor is not alive" );

        if( strong_sensor->is_streaming() )
            throw std::runtime_error( "Cannot change dual RGB rectification while streaming!" );

        // Validate before reaching FW, so a rejected value never changes the device state
        if( ! is_valid( value ) )
            throw invalid_value_exception( rsutils::string::from()
                                           << "set(...) failed! " << value << " is not a valid value" );

        command cmd( ds::d500_fw_cmd::CUSTOM_CMD, DUAL_RGB_RECTIFY_SUB_CMD, static_cast< uint32_t >( value ) );
        _hwm->send( cmd );

        bool_option::set( value );
    }

    d500_enable_aligned_depth_option::d500_enable_aligned_depth_option( const std::weak_ptr< uvc_sensor > & raw_ep )
        : uvc_xu_option< uint8_t >( raw_ep,
                                    ds::depth_xu,
                                    ds::d500_xu_id::ALIGN_DEPTH,
                                    "Device-side depth-to-color alignment. Returns Z16 in the color viewport.",
                                    false ) // Not settable while streaming
        , _sensor( raw_ep )
        , _aligned( uvc_xu_option< uint8_t >::query() != 0.f )
    {
    }

    void d500_enable_aligned_depth_option::set( float value )
    {
        auto sensor = _sensor.lock();
        if( sensor && sensor->is_opened() )
            throw wrong_api_call_sequence_exception( "Align Depth cannot be changed while the sensor is open!" );

        uvc_xu_option< uint8_t >::set( value );

        // Read back rather than cache what we asked for (in case of failure). The cache is what is_aligned() reports
        // so it has to be what the firmware ended up with.
        update( uvc_xu_option< uint8_t >::query() != 0.f );
    }

    float d500_enable_aligned_depth_option::query() const
    {
        // cache is updated by set(), not here, so the intrinsics hot path stays free of FW round trips and of observer side effects
        return uvc_xu_option< uint8_t >::query();
    }

    bool d500_enable_aligned_depth_option::is_read_only() const
    {
        auto sensor = _sensor.lock();
        return sensor && sensor->is_opened();
    }

    // Called from set() and the constructor only, so the observers run on the caller's thread with no frame or extrinsics work in flight
    void d500_enable_aligned_depth_option::update( bool aligned ) const
    {
        if( _aligned.exchange( aligned ) == aligned )
            return;
        for( auto & observer : _observers )
            observer( aligned );
    }

    // Full Passive Depth delivers only laser-off frames; an expired or unregistered mode option means the device
    // has no such mode and nothing is gated.
    static bool in_full_passive_depth( const std::weak_ptr< passive_depth_mode_option > & mode )
    {
        auto strong = mode.lock();
        return strong && strong->is_full_passive();
    }

    // The Passive Depth mode reconfigures the shared depth / dual-RGB pipeline, so it and the AE policy are set only
    // with the streams stopped.
    static bool sensor_is_streaming( const std::weak_ptr< uvc_sensor > & ep )
    {
        auto sensor = ep.lock();
        return sensor && sensor->is_streaming();
    }

    passive_depth_locked_option::passive_depth_locked_option( std::shared_ptr< option > proxy,
                                                              const std::weak_ptr< passive_depth_mode_option > & passive_depth_mode,
                                                              const std::weak_ptr< uvc_sensor > & raw_ep )
        : proxy_option( proxy )
        , _passive_depth_mode( passive_depth_mode )
        , _raw_ep( raw_ep )
    {
    }

    bool passive_depth_locked_option::alternating_while_streaming() const
    {
        auto mode = _passive_depth_mode.lock();
        return mode && mode->is_alternating() && sensor_is_streaming( _raw_ep );
    }

    void passive_depth_locked_option::set( float value )
    {
        if( in_full_passive_depth( _passive_depth_mode ) )
            throw invalid_value_exception( "Laser controls cannot be changed in Passive Depth mode 'Full'!" );
        if( alternating_while_streaming() )
            throw invalid_value_exception( "Emitter Enabled cannot be changed while streaming in Passive Depth mode 'Alternating'!" );

        proxy_option::set( value );
    }

    bool passive_depth_locked_option::is_read_only() const
    {
        return in_full_passive_depth( _passive_depth_mode ) || alternating_while_streaming() || proxy_option::is_read_only();
    }

    colored_ir_ae_policy_option::colored_ir_ae_policy_option( const std::weak_ptr< uvc_sensor > & raw_ep,
                                                              const std::map< float, std::string > & description_per_value,
                                                              std::function< bool() > laser_off )
        : uvc_xu_option< uint8_t >( raw_ep,
                                    ds::depth_xu,
                                    ds::d500_xu_id::COLORED_IR_AE_POLICY,
                                    "Auto exposure policy for sensor with both color and depth streams",
                                    description_per_value,
                                    false ) // Not settable while streaming
        , _laser_off( std::move( laser_off ) )
    {
    }

    void colored_ir_ae_policy_option::set( float value )
    {
        if( value == RS2_COLORED_IR_AUTO_EXPOSURE_HYBRID && _laser_off() )
            throw invalid_value_exception( "Hybrid auto exposure is not available in Full Passive Depth or without a projector!" );

        uvc_xu_option< uint8_t >::set( value );
    }

    option_range colored_ir_ae_policy_option::get_range() const
    {
        auto range = uvc_xu_option< uint8_t >::get_range();
        if( _laser_off() )
        {
            range.max = RS2_COLORED_IR_AUTO_EXPOSURE_COLOR_PRIORITY;
            range.def = std::min( range.def, range.max );  // the FW default is Hybrid
        }
        return range;
    }

    bool colored_ir_ae_policy_option::is_read_only() const
    {
        return sensor_is_streaming( _ep );
    }

    passive_depth_mode_option::passive_depth_mode_option( const std::weak_ptr< uvc_sensor > & raw_ep,
                                                          const std::map< float, std::string > & description_per_value )
        : uvc_xu_option< uint8_t >( raw_ep,
                                    ds::depth_xu,
                                    ds::d500_xu_id::PASSIVE_DEPTH,
                                    "Which depth frames are delivered: active (laser on) only, active and passive, or passive "
                                    "(laser off) only. Set with the streams stopped",
                                    description_per_value,
                                    false ) // Not settable while streaming
        , _mode( RS2_PASSIVE_DEPTH_MODE_DISABLED )
    {
        // Seeded here so the cache is valid from the start. The caller only builds this on firmware that
        // carries the control, so the guard is for a firmware that reports the version but not the XU.
        try
        {
            _mode = static_cast< int >( uvc_xu_option< uint8_t >::query() );
        }
        catch( const std::exception & )
        {
        }
    }

    void passive_depth_mode_option::set( float value )
    {
        {
            std::lock_guard< std::mutex > lock( _set_mutex );
            uvc_xu_option< uint8_t >::set( value );

            // Read back rather than cache what we asked for, so the gated controls follow what the firmware
            // took. A read-back that fails must not leave the previous mode cached, so fall back to the
            // value we just wrote - the write itself succeeded, so it is the better of the two guesses.
            try
            {
                _mode = static_cast< int >( uvc_xu_option< uint8_t >::query() );
            }
            catch( const std::exception & e )
            {
                _mode = static_cast< int >( value );
                LOG_WARNING( "Passive Depth mode set but could not be read back: " << e.what() );
            }
        }

        if( value != RS2_PASSIVE_DEPTH_MODE_FULL )
            return;

        // Firmware runs Full Passive on Color Priority but leaves the reported policy alone, so move it here -
        // otherwise the control keeps showing a policy the device is not using.
        if( auto ae_policy = _ae_policy.lock() )
        {
            try
            {
                ae_policy->set( RS2_COLORED_IR_AUTO_EXPOSURE_COLOR_PRIORITY );
            }
            catch( const std::exception & e )
            {
                LOG_WARNING( "Could not move the AE policy to Color Priority for Full Passive Depth: " << e.what() );
            }
        }
    }

    bool passive_depth_mode_option::is_read_only() const
    {
        return sensor_is_streaming( _ep );
    }

    power_line_freq_option::power_line_freq_option(const std::weak_ptr< uvc_sensor >& ep, rs2_option id,
        const std::map< float, std::string >& description_per_value) :
        uvc_pu_option(ep, id, description_per_value) {}
    
    d500_external_sync_mode::d500_external_sync_mode( hw_monitor & hwm, const std::weak_ptr< sensor_base > & ep,
                                                      const std::map< float, std::string > & description_per_value )
        : _hwm( hwm )
        , _sensor( ep )
        , _description_per_value( description_per_value )
    {
        _range = { RS2_D500_INTERCAM_SYNC_PWM_MASTER,
                   RS2_D500_INTERCAM_SYNC_EXTERNAL_MASTER,
                   1,
                   RS2_D500_INTERCAM_SYNC_PWM_MASTER };
    }

    void d500_external_sync_mode::set( float value )
    {
        auto strong_sensor = _sensor.lock();
        if( ! strong_sensor )
            throw invalid_value_exception( "Cannot set option as sensor is not alive" );

        if( strong_sensor->is_streaming() )
            throw std::runtime_error( "Cannot change external sync mode while streaming!" );

        if( value != RS2_D500_INTERCAM_SYNC_PWM_MASTER && value != RS2_D500_INTERCAM_SYNC_EXTERNAL_MASTER )
            throw invalid_value_exception( rsutils::string::from()
                                           << "d500_external_sync_mode::set invalid value " << value );

        command cmd( ds::SET_CAM_SYNC );

        cmd.param1 = static_cast< int >( value );
        cmd.require_response = false;

        _hwm.send( cmd );
        _record_action( *this );
    }

    float d500_external_sync_mode::query() const
    {
        command cmd( ds::GET_CAM_SYNC );
        auto res = _hwm.send( cmd );
        if( res.empty() )
            throw invalid_value_exception( "d500_external_sync_mode::query result is empty!" );

        return static_cast< float >( res[0] );
    }

    bool d500_external_sync_mode::is_read_only() const 
    { 
        auto strong_sensor = _sensor.lock();
        return strong_sensor && strong_sensor->is_opened();
    }

    const char * d500_external_sync_mode::get_value_description( float val ) const
    {
        try
        {
            return _description_per_value.at( val ).c_str();
        }
        catch( std::out_of_range )
        {
            throw invalid_value_exception( rsutils::string::from()
                                           << "d500_external_sync_mode description of value " << val << " not found." );
        }
    }
} // namespace librealsense
