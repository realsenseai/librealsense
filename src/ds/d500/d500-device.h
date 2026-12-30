// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2022 RealSense, Inc. All Rights Reserved.

#pragma once

#include "d500-private.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <functional>
#include "hw_monitor_extended_buffers.h"

#include "core/debug.h"
#include "core/extension.h"
#include "global_timestamp_reader.h"
#include "fw-update/fw-update-device-interface.h"

#include "ds/ds-device-common.h"
#include "backend-device.h"
#include "d500-auto-calibration.h"
#include <src/device-calibration.h>
#include <src/core/video.h>
#include <src/depth-sensor.h>

#include <rsutils/lazy.h>

#include <src/embedded-filter-interface.h>


namespace librealsense
{
    class d500_device;

    class d500_depth_sensor
        : public synthetic_sensor
        , public video_sensor_interface
        , public depth_stereo_sensor
        , public roi_sensor_base
    {
    public:
        explicit d500_depth_sensor( d500_device * owner, std::shared_ptr< uvc_sensor > uvc_sensor );

        processing_blocks get_recommended_processing_blocks() const override;
        rs2_intrinsics get_intrinsics( const stream_profile & profile ) const override;
        void set_frame_metadata_modifier( on_frame_md callback ) override;
        void open( const stream_profiles & requests ) override;
        void close() override;
        stream_profiles get_camera_active_streams() const override;
        rs2_intrinsics get_color_intrinsics( const stream_profile & profile ) const;
        stream_profiles init_stream_profiles() override;
        float get_depth_scale() const override;
        void set_depth_scale( float val );
        float get_stereo_baseline_mm() const override;
        float get_preset_max_value() const override;

        embedded_filters get_supported_embedded_filters() const override { return _embedded_filters; }
        void add_embedded_filter( std::shared_ptr< embedded_filter_interface > filter );

        // Streams contributed by feature mixins (e.g. dual-color) that this sensor physically carries. They are
        // assigned to matching profiles (by stream type + index) during init_stream_profiles.
        void add_stream( std::shared_ptr< stream_interface > stream ) { _extra_streams.push_back( stream ); }

    protected:
        d500_device * _owner;
        mutable std::atomic< float > _depth_units;
        float _stereo_baseline_mm;

    private:
        embedded_filters _embedded_filters;
        std::vector< std::shared_ptr< stream_interface > > _extra_streams;
    };

    class ds_thermal_monitor;
    class ds_devices_common;
    class d500_info;
    class d500_mipi_device;
    class d500_enable_aligned_depth_option;
    namespace health {
    class health_monitor;
    }

    namespace platform {
        struct backend_device_group;
    }

    class d500_device
        : public virtual backend_device
        , public debug_interface
        , public global_time_interface
        , public d500_auto_calibrated
        , public updatable
        , public extendable_interface
        , public calibration_change_device
    {
    public:
        std::shared_ptr<synthetic_sensor> create_depth_device(std::shared_ptr<context> ctx,
            const std::vector<platform::uvc_device_info>& all_device_infos);

        synthetic_sensor& get_depth_sensor()
        {
            return dynamic_cast<synthetic_sensor&>(get_sensor(_depth_device_idx));
        }

        std::shared_ptr< uvc_sensor > get_raw_depth_sensor()
        {
            synthetic_sensor & depth_sensor = get_depth_sensor();
            return std::dynamic_pointer_cast< uvc_sensor >( depth_sensor.get_raw_sensor() );
        }

        d500_device( std::shared_ptr< const d500_info > const & );
        ~d500_device() override;

        std::shared_ptr<ds::d500_hwmon_response> _hw_monitor_response;

        std::vector<uint8_t> send_receive_raw_data(const std::vector<uint8_t>& input) override;

        std::vector<uint8_t> build_command(uint32_t opcode,
            uint32_t param1 = 0,
            uint32_t param2 = 0,
            uint32_t param3 = 0,
            uint32_t param4 = 0,
            uint8_t const* data = nullptr,
            size_t dataLength = 0) const override;

        void hardware_reset() override;

        platform::usb_spec get_usb_spec() const;
        virtual double get_device_time_ms() override;

        void enter_update_state() const override;
        std::vector<uint8_t> backup_flash( rs2_update_progress_callback_sptr callback ) override;
        void update_flash(const std::vector<uint8_t>& image, rs2_update_progress_callback_sptr callback, int update_mode) override;
        bool check_fw_compatibility( const std::vector<uint8_t>& image ) const override { return true; };
        std::string get_opcode_string(int opcode) const override;

        // Runtime opt-in for update_device_interface on GMSL only (see d500_mipi_device), and for the health monitor.
        bool extend_to( rs2_extension extension_type, void ** ptr ) override;

        // What the sensor opened, plus its profiles that the camera runs according to GET_PROFILES
        stream_profiles camera_active_streams( const sensor_interface & sensor ) const;
        // Until the camera runs a newly opened stream, it refuses other commits, such as Depth's
        void wait_for_streams( const stream_profiles & profiles ) const;

    protected:
        // The camera's GET_PROFILES records; empty on FW without it
        std::vector< ds::d500_stream_record > read_running_profiles() const;
        std::shared_ptr<ds_device_common> _ds_device_common;

        std::vector<uint8_t> get_d500_raw_calibration_table(ds::d500_calibration_table_id table_id) const;
        std::vector<uint8_t> get_new_calibration_table() const;

        inline bool is_camera_in_advanced_mode() const { return true; } // d500 devices always in advanced mode

        float get_stereo_baseline_mm() const;

        ds::ds_caps parse_device_capabilities( const std::vector<uint8_t>& gvd_buf ) const;
        void get_gvd_details(const std::vector<uint8_t>& gvd_buff, ds::d500_gvd_parsed_fields* parsed_fields) const;

        bool check_symmetrization_enabled() const;

        command get_firmware_logs_command() const;

        void register_converters( synthetic_sensor & depth_sensor );

        void init( std::shared_ptr< context > ctx, const platform::backend_device_group & group );
        void register_connection_info( platform::usb_spec usb_spec );
        void register_features();
        // Registers the DPP composite embedded filters (decimation, temporal, close range) shared by
        // every non-safety D5X5 subclass. Gated per transport - USB and MIPI publish these on
        // different FW versions. Called from each subclass ctor; no-op below the required FW.
        void register_dpp_embedded_filters();
        void set_imu_type( const std::vector< uint8_t > & gvd_buf, ds::d500_gvd_parsed_fields * parsed_fields );
        static bool is_xu_published( const std::shared_ptr< uvc_sensor > & ep, const platform::extension_unit & xu,
                                     uint8_t control, int size, rs2_option id = RS2_OPTION_COUNT,
                                     platform::control_range * range = nullptr );
        static bool is_pu_published( const std::shared_ptr< uvc_sensor > & ep, const platform::processing_unit & pu,
                                     rs2_option id );
        // GMSL MUX control: have the camera produce a stream multiplexed on the IR node at this profile, or stop it
        void enable_muxed_stream( uint32_t stream_id, bool on, uint32_t width, uint32_t height, uint32_t fps, uint8_t format = 0 );
        // The enable_muxed_stream() callback of a stream the camera takes by rate alone
        platform::muxed_stream_enable muxed_stream_enabler();
        // The camera's state of a GMSL MUX stream; false when the camera does not know the stream, throws if the query fails.
        // The deadline is how long a not-ready camera is retried
        bool query_muxed_stream( uint32_t stream_id, ds::d500_mux_state & state, std::chrono::steady_clock::time_point deadline ) const;
        std::vector< uint8_t > send_mux_command( const command & cmd, std::chrono::steady_clock::time_point deadline, hwmon_response_type & response ) const;
        // Until its tracker has stopped, the camera rejects the other MUX streams as if it did not know them
        void wait_for_pose_stop( std::chrono::steady_clock::time_point deadline ) const;
        // The USB GET_PROFILES XU reply; empty when the device has no such control, throws if the read fails
        virtual std::vector< uint8_t > read_profiles_xu() const;
        // The GMSL GET_PROFILES reply; empty on camera FW without the command, throws if it fails
        std::vector< uint8_t > read_profiles_mux() const;
        friend class d500_depth_sensor;

        std::shared_ptr<hw_monitor_extended_buffers> _hw_monitor;
        firmware_version _fw_version;
        ds::ds_caps _device_capabilities;
        bool has_projector() const { return ( _device_capabilities & ds::ds_caps::CAP_ACTIVE_PROJECTOR ) == ds::ds_caps::CAP_ACTIVE_PROJECTOR; }

        std::shared_ptr<stream_interface> _depth_stream;
        std::shared_ptr<stream_interface> _left_ir_stream;
        std::shared_ptr<stream_interface> _right_ir_stream;

        uint8_t _depth_device_idx;

        std::shared_ptr< d500_enable_aligned_depth_option > _aligned_depth_option;

        rsutils::lazy< std::vector< uint8_t > > _coefficients_table_raw;
        rsutils::lazy< std::vector< uint8_t > > _new_calib_table_raw;

        std::shared_ptr<polling_error_handler> _polling_error_handler;
        std::shared_ptr<ds_thermal_monitor> _thermal_monitor;
        std::shared_ptr< rsutils::lazy< rs2_extrinsics > > _left_right_extrinsics;
        rsutils::lazy< std::vector< uint8_t > > _color_calib_table_raw;
        std::shared_ptr< rsutils::lazy< rs2_extrinsics > > _color_extrinsic;
        bool _is_locked = true;
        bool _is_symmetrization_enabled = true;
        bool _is_mipi_device = false;

        // The camera answers GET_PROFILES: GMSL assumes it and clears it on a "not supported" answer, USB probes the control at init
        mutable std::atomic< bool > _profiles_supported{ false };

        // Populated in init() only when _is_mipi_device is true.
        std::unique_ptr< d500_mipi_device > _mipi_device;

        // Null when the camera has none. Over USB the camera is asked on first use.
        rsutils::lazy< std::shared_ptr< health::health_monitor > > _health_monitor;
        std::atomic< health::health_monitor * > _used_health_monitor{ nullptr };  // unlike the lazy one, doesn't ask the camera
    };
}
