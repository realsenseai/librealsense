// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2022-4 RealSense, Inc. All Rights Reserved.

#include "metadata-parser.h"
#include "metadata.h"
#include <src/backend.h>
#include <src/platform/platform-utils.h>

#include "d500-device.h"
#include "d500-color.h"
#include "d500-mipi-device.h"
#include "d500-private.h"
#include "d500-options.h"
#include "d500-info.h"
#include <src/ds/ds-options.h>
#include <src/ds/ds-timestamp.h>
#include <src/ds/ds-thermal-monitor.h>
#include <src/core/intent-device-interface.h>
#include "stream.h"
#include "environment.h"

#include <src/ds/features/amplitude-factor-feature.h>
#include <src/ds/features/auto-exposure-roi-feature.h>
#include <src/ds/features/decimation-filter-feature.h>
#include <src/ds/features/temporal-filter-feature.h>
#include <src/ds/features/icr-filter-feature.h>

#include "proc/embedded-filter-base.h"
#include "proc/depth-formats-converter.h"
#include "proc/y8i-to-y8y8.h"
#include "proc/y16i-10msb-to-y16y16.h"

#include <rsutils/type/fourcc.h>
using rs_fourcc = rsutils::type::fourcc;

#include <rsutils/string/from.h>
#include <rsutils/string/hexdump.h>
#include <rsutils/time/timer.h>
#include <rsutils/version.h>

#include <vector>
#include <string>
#include <chrono>
#include <cstring>
#include <thread>
#include <algorithm>

#include <src/ds/d500/d500-debug-protocol-calibration-engine.h>

#ifdef HWM_OVER_XU
constexpr bool hw_mon_over_xu = true;
#else
constexpr bool hw_mon_over_xu = false;
#endif

namespace librealsense
{
    std::map<uint32_t, rs2_format> d500_depth_fourcc_to_rs2_format = {
        {rs_fourcc('Y','U','Y','2'), RS2_FORMAT_YUYV},
        {rs_fourcc('Y','U','Y','V'), RS2_FORMAT_YUYV},
        {rs_fourcc('Y','8','I',' '), RS2_FORMAT_Y8I},
        {rs_fourcc('W','1','0',' '), RS2_FORMAT_W10},
        {rs_fourcc('Y','1','6',' '), RS2_FORMAT_Y16},
        {rs_fourcc('Y','1','2','I'), RS2_FORMAT_Y12I},
        {rs_fourcc('Y','1','6','I'), RS2_FORMAT_Y16I},
        {rs_fourcc('Z','1','6',' '), RS2_FORMAT_Z16},
        {rs_fourcc('R','G','B','2'), RS2_FORMAT_BGR8},
        {rs_fourcc('M','J','P','G'), RS2_FORMAT_MJPEG},
        {rs_fourcc('B','Y','R','2'), RS2_FORMAT_RAW16}
    };

    std::map<uint32_t, rs2_stream> d500_depth_fourcc_to_rs2_stream = {
        {rs_fourcc('Y','U','Y','2'), RS2_STREAM_COLOR},
        {rs_fourcc('Y','U','Y','V'), RS2_STREAM_COLOR},
        {rs_fourcc('Y','8','I',' '), RS2_STREAM_INFRARED},
        {rs_fourcc('W','1','0',' '), RS2_STREAM_INFRARED},
        {rs_fourcc('Y','1','6',' '), RS2_STREAM_INFRARED},
        {rs_fourcc('Y','1','2','I'), RS2_STREAM_INFRARED},
        {rs_fourcc('Y','1','6','I'), RS2_STREAM_INFRARED},
        {rs_fourcc('R','G','B','2'), RS2_STREAM_INFRARED},
        {rs_fourcc('Z','1','6',' '), RS2_STREAM_DEPTH},
        {rs_fourcc('Z','1','6','H'), RS2_STREAM_DEPTH},
        {rs_fourcc('B','Y','R','2'), RS2_STREAM_COLOR},
        {rs_fourcc('M','J','P','G'), RS2_STREAM_COLOR}
    };

    std::vector<uint8_t> d500_device::send_receive_raw_data(const std::vector<uint8_t>& input)
    {
        return _hw_monitor->send(input);
    }
    
    std::vector<uint8_t> d500_device::build_command(uint32_t opcode,
        uint32_t param1,
        uint32_t param2,
        uint32_t param3,
        uint32_t param4,
        uint8_t const * data,
        size_t dataLength) const
    {
        return _hw_monitor->build_command(opcode, param1, param2, param3, param4, data, dataLength);
    }

    void d500_device::hardware_reset()
    {
        _ds_device_common->hardware_reset();
    }

    void d500_device::enter_update_state() const
    {
        // preparing HWM command
        command cmd(ds::DFU);
        cmd.param1 = (_pid == ds::D585S_PID || _pid == ds::D585_LEGACY_PID) ? 0 : 1;
        cmd.require_response = false;

        _ds_device_common->enter_update_state(cmd);
    }

    std::vector<uint8_t> d500_device::backup_flash( rs2_update_progress_callback_sptr callback )
    {
        // No flash backup process for D500 device
        return std::vector< uint8_t >{};
    }

    void d500_device::update_flash(const std::vector<uint8_t>& image, rs2_update_progress_callback_sptr callback, int update_mode)
    {
        throw not_implemented_exception("D500 device does not support unsigned FW update");
    }

    std::string d500_device::get_opcode_string(int opcode) const 
    {
        return _hw_monitor_response->hwmon_error2str(opcode);
    }

    d500_depth_sensor::d500_depth_sensor( d500_device * owner,std::shared_ptr<uvc_sensor> uvc_sensor)
        : synthetic_sensor(ds::DEPTH_STEREO, uvc_sensor, owner, d500_depth_fourcc_to_rs2_format, d500_depth_fourcc_to_rs2_stream)
        , _owner(owner)
        , _depth_units(-1)
    {
    }

    processing_blocks d500_depth_sensor::get_recommended_processing_blocks() const
    {
        return get_ds_depth_recommended_proccesing_blocks();
    }

    rs2_intrinsics d500_depth_sensor::get_intrinsics( const stream_profile & profile ) const
    {
        // Aligned depth is a depth-sized virtual rectified color viewport, so per FW it is interpreted with
        // rectified color intrinsics scaled and cropped to the depth dimensions - not with depth's own.
        // In Dual RGB the aligned-to color is Color 1, the left imager, which shares depth's own intrinsics.
        if( profile.stream == RS2_STREAM_DEPTH && _owner->_aligned_depth_option
            && _owner->_aligned_depth_option->is_aligned() && ! ds::is_dual_rgb_pid( _owner->_pid ) )
            return get_color_intrinsics( profile );

        return get_d500_intrinsic_by_resolution(
            *_owner->_coefficients_table_raw,
            ds::d500_calibration_table_id::depth_calibration_id,
            profile.width, profile.height, _owner->_is_symmetrization_enabled);
    }

    void d500_depth_sensor::set_frame_metadata_modifier( on_frame_md callback )
    {
        _metadata_modifier = callback;
        auto s = get_raw_sensor().get();
        auto uvc = As< librealsense::uvc_sensor >(s);
        if(uvc)
            uvc->set_frame_metadata_modifier(callback);
    }

    void d500_depth_sensor::open( const stream_profiles & requests )
    {
        if( ! _owner )
            throw std::runtime_error( "d500_depth_sensor has no owner device" );
        _owner->stream_combination_allowed_or_throw( requests );

        try
        {
            group_multiple_fw_calls(*this, [&]() {
                auto color = _owner->_is_mipi_device && _owner->get_pid() == ds::D585_3C_PROTO_PID
                    ? As< d500_color >( _owner )
                    : nullptr;
                // Issue the Depth/IR start commands before the synchronous query
                // can block on the RGB graph. User callbacks are enabled in start().
                bool const query_after_open = color && color->get_color_sensor().is_opened()
                    && !is_opened();
                if( !query_after_open )
                    _depth_units = get_option( RS2_OPTION_DEPTH_UNITS ).query();
                set_frame_metadata_modifier([&](frame_additional_data& data) {data.depth_units = _depth_units.load(); });

                synthetic_sensor::open(requests);

                if( query_after_open )
                {
                    try
                    {
                        _depth_units = get_option( RS2_OPTION_DEPTH_UNITS ).query();
                    }
                    catch( const std::exception & )
                    {
                        try
                        {
                            synthetic_sensor::close();
                        }
                        catch( const std::exception & close_error )
                        {
                            LOG_ERROR( "Failed to close Depth after the depth units query failed: " << close_error.what() );
                        }
                        throw;
                    }
                }

                if( _owner && _owner->_thermal_monitor )
                    _owner->_thermal_monitor->update( true );
            }); //group_multiple_fw_calls
        }
        catch( const backend_exception & )
        {
            // On Windows the depth XU answers again only once the group stops powering the failed stream
            if( auto intent = As< intent_device_interface >( _owner ) )
                intent->throw_if_start_refused();
            throw;
        }
    }

    void d500_depth_sensor::close()
    {
        if( _owner && _owner->_thermal_monitor )
            _owner->_thermal_monitor->update( false );

        synthetic_sensor::close();
    }

    rs2_intrinsics d500_depth_sensor::get_color_intrinsics( const stream_profile & profile ) const
    {
        return get_d500_intrinsic_by_resolution(
            *_owner->_color_calib_table_raw,
            ds::d500_calibration_table_id::rgb_calibration_id,
            profile.width, profile.height);
    }

    /*
    Infrared profiles are initialized with the following logic:
    - If device has color sensor (D415 / D435), infrared profile is chosen with Y8 format
    - If device does not have color sensor:
        * if it is a rolling shutter device (D400 / D410 / D415 / D405), infrared profile is chosen with RGB8 format
        * for other devices (D420 / D430), infrared profile is chosen with Y8 format
    */
    stream_profiles d500_depth_sensor::init_stream_profiles()
    {
        auto lock = environment::get_instance().get_extrinsics_graph().lock();

        auto&& results = synthetic_sensor::init_stream_profiles();

        for (auto&& p : results)
        {
            // Register stream types
            if (p->get_stream_type() == RS2_STREAM_DEPTH)
            {
                assign_stream(_owner->_depth_stream, p);
            }
            else if (p->get_stream_type() == RS2_STREAM_INFRARED && p->get_stream_index() < 2)
            {
                assign_stream(_owner->_left_ir_stream, p);
            }
            else if (p->get_stream_type() == RS2_STREAM_INFRARED  && p->get_stream_index() == 2)
            {
                assign_stream(_owner->_right_ir_stream, p);
            }
            else
            {
                // Streams contributed by feature mixins (e.g. dual-color), matched by stream type + index.
                bool matched = false;
                for (auto&& extra : _extra_streams)
                {
                    if (extra->get_stream_type() == p->get_stream_type() &&
                        extra->get_stream_index() == p->get_stream_index())
                    {
                        assign_stream(extra, p);
                        matched = true;
                        break;
                    }
                }
                if (!matched)
                    LOG_WARNING("d500_depth_sensor: no registered stream for profile type="
                        << p->get_stream_type() << " index=" << p->get_stream_index()
                        << " - profile left unassigned");
            }
            auto&& vid_profile = dynamic_cast<video_stream_profile_interface*>(p.get());

            // Register intrinsics
            if (p->get_format() != RS2_FORMAT_Y16) // Y16 format indicate unrectified images, no intrinsics are available for these
            {
                // TODO: once available, read the dual-color intrinsics from the new dual-color calibration tables instead of reusing IR here.
                const auto&& profile = to_profile(p.get());
                std::weak_ptr<d500_depth_sensor> wp = std::dynamic_pointer_cast<d500_depth_sensor>(this->shared_from_this());
                vid_profile->set_intrinsics([profile, wp]()
                {
                    auto sp = wp.lock();
                    if (sp)
                        return sp->get_intrinsics(profile);
                    else
                        return rs2_intrinsics{};
                });
            }
        }

        return results;
    }

    float d500_depth_sensor::get_depth_scale() const
    {
        if (_depth_units < 0)
            _depth_units = get_option(RS2_OPTION_DEPTH_UNITS).query();
        return _depth_units;
    }

    void d500_depth_sensor::add_embedded_filter( std::shared_ptr< embedded_filter_interface > filter )
    {
        // The filter's composite options are read by this sensor's watcher: one thread, one bulk-operation scope
        if( auto base = std::dynamic_pointer_cast< embedded_filter_base >( filter ) )
        {
            for( auto id : base->get_supported_composite_options() )
                register_composite_option_to_update( id, base->get_composite_option_handler( id ) );
            base->use_sensor_watcher( get_options_watcher() );
        }
        _embedded_filters.push_back( std::move( filter ) );
    }

    void d500_depth_sensor::set_depth_scale( float val )
    {
        _depth_units = val;  // open() installed the modifier that reads it; re-setting it would race the frame thread
    }

    float d500_depth_sensor::get_stereo_baseline_mm() const
    {
        return _owner->get_stereo_baseline_mm();
    }

    float d500_depth_sensor::get_preset_max_value() const
    {
        // Default is the only preset approved for D585 / D535
        return static_cast< float >( ds::d5x5_family_pids.count( _owner->get_pid() ) ? RS2_RS400_VISUAL_PRESET_DEFAULT
                                                                                     : RS2_RS400_VISUAL_PRESET_MEDIUM_DENSITY );
    }

    float d500_device::get_stereo_baseline_mm() const // to be d500 adapted
    {
        using namespace ds;
        float baseline = 100.0f; // so we will have a non zero value if cannot read from table
        try
        {
            auto table = check_calib<d500_coefficients_table>(*_coefficients_table_raw);
            baseline = fabs(table->baseline);
        }
        catch( const std::exception &e )
        {
            LOG_ERROR("Failed reading stereo baseline, using default value --> " << e.what() );
        }

        return baseline;
    }

    std::vector<uint8_t> d500_device::get_d500_raw_calibration_table(ds::d500_calibration_table_id table_id) const // to be d500 adapted
    {
        using namespace ds;
        command cmd(GET_HKR_CONFIG_TABLE, 
            static_cast<int>(d500_calib_location::d500_calib_flash_memory),
            static_cast<int>(table_id),
            static_cast<int>(d500_calib_type::d500_calib_dynamic));
        return _hw_monitor->send(cmd);
    }

    std::vector<uint8_t> d500_device::get_new_calibration_table() const // to be d500 adapted
    {
        command cmd(ds::RECPARAMSGET);
        return _hw_monitor->send(cmd);
    }

    ds::ds_caps d500_device::parse_device_capabilities( const std::vector<uint8_t> &gvd_buf ) const 
    {
        using namespace ds;

        ds_caps val{ds_caps::CAP_UNDEFINED};
        if( gvd_buf[d500_gvd_offsets::active_projector] )
            val |= ds_caps::CAP_ACTIVE_PROJECTOR;
        if( gvd_buf[d500_gvd_offsets::rgb_sensor] )
            val |= ds_caps::CAP_RGB_SENSOR;
        if( gvd_buf[d500_gvd_offsets::imu_sensor] )
            val |= ds_caps::CAP_IMU_SENSOR;
            
        // assuming always true for d500 devices
        val |= ds_caps::CAP_GLOBAL_SHUTTER;
        val |= ds_caps::CAP_INTERCAM_HW_SYNC;

        return val;
    }

    std::shared_ptr<synthetic_sensor> d500_device::create_depth_device(std::shared_ptr<context> ctx,
        const std::vector<platform::uvc_device_info>& all_device_infos)
    {
        using namespace ds;

        std::vector<std::shared_ptr<platform::uvc_device>> depth_devices;
        auto depth_devs_info = filter_by_mi( all_device_infos, 0 );

        for (auto&& info : depth_devs_info) // Filter just mi=0, DEPTH
        {
            auto depth_uvc_device = get_backend()->create_uvc_device(info);
            if (depth_uvc_device)
                depth_devices.push_back(depth_uvc_device);
        }

        if (depth_devs_info.empty() || depth_devices.empty())
        {
            throw backend_exception("cannot access depth sensor");
        }

        std::unique_ptr< frame_timestamp_reader > timestamp_reader_backup( new ds_timestamp_reader() );
        std::unique_ptr<frame_timestamp_reader> timestamp_reader_metadata(new ds_timestamp_reader_from_metadata(std::move(timestamp_reader_backup)));
        auto enable_global_time_option = std::shared_ptr<global_time_option>(new global_time_option());
        auto raw_depth_ep = std::make_shared<uvc_sensor>("Raw Depth Sensor", std::make_shared<platform::multi_pins_uvc_device>(depth_devices),
            std::unique_ptr<frame_timestamp_reader>(new global_timestamp_reader(std::move(timestamp_reader_metadata), _tf_keeper, enable_global_time_option)), this);

        raw_depth_ep->register_xu(depth_xu); // make sure the XU is initialized every time we power the camera

        auto depth_ep = std::make_shared<d500_depth_sensor>(this, raw_depth_ep);

        depth_ep->register_info(RS2_CAMERA_INFO_PHYSICAL_PORT, filter_by_mi(all_device_infos, 0).front().device_path);

        depth_ep->register_option(RS2_OPTION_GLOBAL_TIME_ENABLED, enable_global_time_option);
        
        return depth_ep;
    }

    d500_device::d500_device( std::shared_ptr< const d500_info > const & dev_info )
        : backend_device(dev_info), global_time_interface(),
          d500_auto_calibrated(std::make_shared<d500_debug_protocol_calibration_engine>(this), this),
          _device_capabilities(ds::ds_caps::CAP_UNDEFINED),
          _depth_stream(new stream(RS2_STREAM_DEPTH)),
          _left_ir_stream(new stream(RS2_STREAM_INFRARED, 1)),
          _right_ir_stream(new stream(RS2_STREAM_INFRARED, 2)),
          _hw_monitor_response(std::make_shared<ds::d500_hwmon_response>())
    {
        _depth_device_idx
            = add_sensor( create_depth_device( dev_info->get_context(), dev_info->get_group().uvc_devices ) );
        init( dev_info->get_context(), dev_info->get_group() );
    }

    d500_device::~d500_device()
    {
        // Signal background loops (polling_error_handler) so they exit cleanly on the
        // next tick instead of firing one more failing FW query before being joined.
        _is_alive->store( false );
    }

    bool d500_device::extend_to( rs2_extension extension_type, void ** ptr )
    {
        if( extension_type == RS2_EXTENSION_UPDATE_DEVICE && _mipi_device && ptr )
        {
            *ptr = static_cast< update_device_interface * >( _mipi_device.get() );
            return true;
        }
        return false;
    }

    void d500_device::init(std::shared_ptr<context> ctx,
        const platform::backend_device_group& group)
    {
        using namespace ds;

        auto raw_sensor = get_raw_depth_sensor();
        _pid = group.uvc_devices.front().pid;
        _is_mipi_device = group.uvc_devices.front().is_mipi;

        _color_calib_table_raw = [this]()
        {
            return get_d500_raw_calibration_table(d500_calibration_table_id::rgb_calibration_id);
        };

        if (hw_mon_over_xu || (!group.usb_devices.size()))
        {
            _hw_monitor = std::make_shared<hw_monitor_extended_buffers>(
                std::make_shared<locked_transfer>(
                    std::make_shared<command_transfer_over_xu>( *raw_sensor, depth_xu, DS5_HWMONITOR ),
                    raw_sensor), _hw_monitor_response);
        }
        else
        {
            _hw_monitor = std::make_shared< hw_monitor_extended_buffers >(
                std::make_shared< locked_transfer >( get_backend()->create_usb_device( group.usb_devices.front() ),
                                                     raw_sensor ), _hw_monitor_response);
        }

        _ds_device_common = std::make_shared<ds_device_common>(this, _hw_monitor, _is_mipi_device);

        // Define Left-to-Right extrinsics calculation (lazy)
        // Reference CS - Right-handed; positive [X,Y,Z] point to [Left,Up,Forward] accordingly.
        _left_right_extrinsics = std::make_shared< rsutils::lazy< rs2_extrinsics > >(
            [this]()
            {
                rs2_extrinsics ext = identity_matrix();
                auto table = check_calib<d500_coefficients_table>(*_coefficients_table_raw);
                ext.translation[0] = -0.001f * table->baseline; // mm to meters
                return ext;
            });

        environment::get_instance().get_extrinsics_graph().register_same_extrinsics(*_depth_stream, *_left_ir_stream);
        environment::get_instance().get_extrinsics_graph().register_extrinsics(*_depth_stream, *_right_ir_stream, _left_right_extrinsics);

        register_stream_to_extrinsic_group(*_depth_stream, 0);
        register_stream_to_extrinsic_group(*_left_ir_stream, 0);
        register_stream_to_extrinsic_group(*_right_ir_stream, 0);

        _coefficients_table_raw = [this]() { return get_d500_raw_calibration_table(d500_calibration_table_id::depth_calibration_id); };
        _new_calib_table_raw = [this]() { return get_new_calibration_table(); };

        std::string device_name = (rs500_sku_names.end() != rs500_sku_names.find(_pid)) ? rs500_sku_names.at(_pid) : "RS5xx";

        std::vector<uint8_t> gvd_buff(HW_MONITOR_BUFFER_SIZE);

        auto& depth_sensor = get_depth_sensor();
        auto raw_depth_sensor = get_raw_depth_sensor();

        d500_auto_calibrated::set_depth_sensor( &depth_sensor );

        d500_gvd_parsed_fields gvd_parsed_fields;
        group_multiple_fw_calls(depth_sensor, [&]() {
            
            // D500 device can get enumerated before the whole HW in the camera is ready.
            // Since GVD gather all information from all the HW, it might need some more time to finish all hand shakes.
            // on this case it will return HW_NOT_READY error code.
            // Note: D500 error codes list is different than D400.

            const std::set< int32_t > gvd_retry_errors{ _hw_monitor_response->HW_NOT_READY };

            _hw_monitor->get_gvd( gvd_buff.size(),
                                  gvd_buff.data(),
                                  ds::fw_cmd::GVD,
                                  &gvd_retry_errors );

            get_gvd_details(gvd_buff, &gvd_parsed_fields);
            
            _device_capabilities = parse_device_capabilities( gvd_buff );

            _fw_version = rsutils::version(gvd_parsed_fields.fw_version);

            set_imu_type( gvd_buff, &gvd_parsed_fields );

            _is_symmetrization_enabled = check_symmetrization_enabled();

            _is_locked = _ds_device_common->is_locked( gvd_buff.data(), d500_gvd_offsets::is_camera_locked_offset );


            //EXPOSURE AND GAIN - preparing uvc options
            auto exposure_option = std::make_shared<uvc_xu_option<uint32_t>>(raw_depth_sensor,
                depth_xu,
                DS5_EXPOSURE,
                "Depth Exposure (usec)");
            auto gain_option = std::make_shared<uvc_pu_option>(raw_depth_sensor, RS2_OPTION_GAIN);

            //AUTO EXPOSURE
            auto enable_auto_exposure = std::make_shared<uvc_xu_option<uint8_t>>(raw_depth_sensor,
                depth_xu,
                DS5_ENABLE_AUTO_EXPOSURE,
                "Enable Auto Exposure");
            depth_sensor.register_option(RS2_OPTION_ENABLE_AUTO_EXPOSURE, enable_auto_exposure);

            //EXPOSURE
            depth_sensor.register_option(RS2_OPTION_EXPOSURE,
                std::make_shared<auto_disabling_control>(
                    exposure_option,
                    enable_auto_exposure));

            //GAIN
            depth_sensor.register_option(RS2_OPTION_GAIN,
                std::make_shared<auto_disabling_control>(
                    gain_option,
                    enable_auto_exposure));

            if ((_device_capabilities & ds_caps::CAP_INTERCAM_HW_SYNC) == ds_caps::CAP_INTERCAM_HW_SYNC)
            {
                // The sync-mode XU ships on FW >= 7.58.40929.13516. D585S runs a separate 8.x FW line
                // with no such XU, so it keeps the HW-monitor SET/GET_CAM_SYNC path regardless of FW
                // version.
                if( _pid != ds::D585S_PID && _fw_version >= firmware_version( "7.58.40929.13516" ) )
                {
                    // GMSL: the d4xx driver exposes range 0..2 and skip-masks 1 (Master) for D5xx, so only 0:Internal, 2:External are labeled;
                    // USB: FW register 0x2C uses the D500-native 2:Internal, 3:External. Different range → different
                    // labels are needed for the viewer to render this as an enum combo rather than a slider.
                    std::map< float, std::string > description_per_value = _is_mipi_device
                        ? std::map< float, std::string >{ { 0.f, "Internal" },
                                                          { 2.f, "External" } }
                        : std::map< float, std::string >{ { 2.f, "Internal" },
                                                          { 3.f, "External" } };
                    const char * desc = _is_mipi_device
                        ? "Inter-camera synchronization mode: 0:Internal, 2:External"
                        : "Inter-camera synchronization mode: 2:Internal, 3:External";
                    depth_sensor.register_option( RS2_OPTION_INTER_CAM_SYNC_MODE,
                                                  std::make_shared< uvc_xu_option< uint16_t > >(
                                                      raw_depth_sensor,
                                                      depth_xu,
                                                      d500_xu_id::EXTERNAL_SYNC_MODE,
                                                      desc,
                                                      description_per_value,
                                                      false /* allow_set_while_streaming */ ) );
                }
                else
                {
                    // Legacy FW may still report modes 0 or 1 from a persistent state written
                    // before the enumeration was narrowed; keep labels for those so the
                    // current-value string resolves. Selectable set stays 2/3 (option range).
                    std::map< float, std::string > description_per_value = { { 0.f, "No Sync" },
                                                                             { 1.f, "RGB master" },
                                                                             { 2.f, "Internal" },
                                                                             { 3.f, "External" } };
                    depth_sensor.register_option( RS2_OPTION_INTER_CAM_SYNC_MODE,
                                                  std::make_shared< d500_external_sync_mode >( *_hw_monitor,
                                                                                               raw_depth_sensor,
                                                                                               description_per_value ) );
                }
            }

            depth_sensor.register_option(RS2_OPTION_STEREO_BASELINE, std::make_shared<const_value_option>("Distance in mm between the stereo imagers",
                    rsutils::lazy< float >( [this]() { return get_stereo_baseline_mm(); } ) ) );

            // Proto HW does not support boot priority
            if( ds::d5x5_family_pids.count( _pid ) && _pid != ds::D585_2C_PROTO_PID && _pid != ds::D585_3C_PROTO_PID
                && is_xu_published( raw_depth_sensor, depth_xu, d500_xu_id::BOOT_PRIORITY,
                                    sizeof( uint8_t ), RS2_OPTION_BOOT_PRIORITY ) )
                depth_sensor.register_option(
                    RS2_OPTION_BOOT_PRIORITY,
                    std::make_shared< uvc_xu_option< uint8_t > >(
                        raw_depth_sensor,
                        depth_xu,
                        d500_xu_id::BOOT_PRIORITY,
                        "Select the preferred link for the next boot",
                        std::map< float, std::string >{ { 0.f, "GMSL First" }, { 1.f, "USB First" } },
                        false /* not settable while streaming */ ) );

            {
                auto depth_scale = std::make_shared<depth_scale_option>(*_hw_monitor);
                auto depth_sensor = As<d500_depth_sensor, synthetic_sensor>(&get_depth_sensor());
                assert(depth_sensor);

                depth_scale->add_observer([depth_sensor](float val)
                {
                    depth_sensor->set_depth_scale(val);
                });

                depth_sensor->register_option(RS2_OPTION_DEPTH_UNITS, depth_scale);
            }

            // defining the temperature options
            auto pvt_temperature = std::make_shared< temperature_xu_option >(raw_depth_sensor,
                                                                             depth_xu,
                                                                             d500_xu_id::PVT_TEMPERATURE,
                                                                             "PVT Temperature");

            auto ohm_temperature = std::make_shared< temperature_xu_option >(raw_depth_sensor,
                                                                             depth_xu,
                                                                             d500_xu_id::OHM_TEMPERATURE,
                                                                             "OHM Temperature");

            // registering the temperature options
            depth_sensor.register_option(RS2_OPTION_SOC_PVT_TEMPERATURE, pvt_temperature);
            depth_sensor.register_option(RS2_OPTION_OHM_TEMPERATURE, ohm_temperature);

            if (d500_projector_temperature_pids.count(_pid))
            {
                auto proj_temperature = std::make_shared< temperature_xu_option >(raw_depth_sensor,
                                                                                  depth_xu,
                                                                                  d500_xu_id::PROJECTOR_TEMPERATURE,
                                                                                  "Projector Temperature");
                depth_sensor.register_option(RS2_OPTION_PROJECTOR_TEMPERATURE, proj_temperature);
            }

            if( d5x5_dual_rgb_mode_pids.count( _pid )
                && _fw_version >= firmware_version( "7.58.40897.13078" ) )
            {
                // The camera rejects a reset sent right after the write, so wait for the new mode to read back
                depth_sensor.register_option( RS2_OPTION_SENSORS_CONFIG_MODE,
                    std::make_shared< ensure_set_xu_option< uint8_t > >(
                        raw_depth_sensor,
                        depth_xu,
                        d500_xu_id::DUAL_RGB_MODE,
                        "Dedicated color sensor (0) vs dual RGB (1). Requires a hardware reset to take effect.",
                        std::map< float, std::string >{ { 0.f, "Dedicated Color Sensor" }, { 1.f, "Dual RGB" } },
                        std::chrono::milliseconds( 250 ),
                        false /* not settable while streaming */ ) );
            }

            auto error_control = std::make_shared< uvc_xu_option< uint8_t > >( raw_depth_sensor,
                                                                               depth_xu,
                                                                               DS5_ERROR_REPORTING,
                                                                               "Error reporting" );

            _polling_error_handler = std::make_shared< polling_error_handler >(
                1000,
                error_control,
                std::weak_ptr<std::atomic<bool>>( _is_alive ),
                raw_depth_sensor->get_notifications_processor(),
                std::make_shared< ds_notification_decoder >( d500_fw_error_report ) );

            depth_sensor.register_option( RS2_OPTION_ERROR_POLLING_ENABLED,
                                          std::make_shared< polling_errors_disable >( _polling_error_handler ) );

        }); //group_multiple_fw_calls

        // attributes of md_capture_timing
        auto md_prop_offset = metadata_raw_mode_offset +
            offsetof(md_depth_mode, depth_y_mode) +
            offsetof(md_depth_y_normal_mode, intel_capture_timing);
        
        // attributes of md_capture_stats
       auto md_prop_offset_stats = metadata_raw_mode_offset +
            offsetof(md_depth_mode, depth_y_mode) +
            offsetof(md_depth_y_normal_mode, intel_capture_stats);

        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_COUNTER, make_attribute_parser(&md_capture_timing::frame_counter, md_capture_timing_attributes::frame_counter_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_SENSOR_TIMESTAMP, 
            make_rs400_sensor_ts_parser(make_attribute_parser(&md_capture_stats::hw_timestamp, md_capture_stat_attributes::hw_timestamp_attribute, md_prop_offset_stats),
                make_attribute_parser(&md_capture_timing::sensor_timestamp, md_capture_timing_attributes::sensor_timestamp_attribute, md_prop_offset)));

        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_TIMESTAMP, make_attribute_parser(&md_capture_stats::hw_timestamp, md_capture_stat_attributes::hw_timestamp_attribute, md_prop_offset_stats));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_WHITE_BALANCE, make_attribute_parser(&md_capture_stats::white_balance, md_capture_stat_attributes::white_balance_attribute, md_prop_offset_stats));

        // attributes of md_depth_control
        md_prop_offset = metadata_raw_mode_offset +
            offsetof(md_depth_mode, depth_y_mode) +
            offsetof(md_depth_y_normal_mode, intel_depth_control);

        depth_sensor.register_metadata(RS2_FRAME_METADATA_GAIN_LEVEL, make_attribute_parser(&md_depth_control::manual_gain, md_depth_control_attributes::gain_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_ACTUAL_EXPOSURE, make_attribute_parser(&md_depth_control::manual_exposure, md_depth_control_attributes::exposure_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_AUTO_EXPOSURE, make_attribute_parser(&md_depth_control::auto_exposure_mode, md_depth_control_attributes::ae_mode_attribute, md_prop_offset));

        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_LASER_POWER, make_attribute_parser(&md_depth_control::laser_power, md_depth_control_attributes::laser_pwr_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_LASER_POWER_MODE, make_attribute_parser(&md_depth_control::emitterMode, md_depth_control_attributes::emitter_mode_attribute, md_prop_offset,
            [](const rs2_metadata_type& param) { return param == 1 ? 1 : 0; })); // starting at version 2.30.1 this control is superceeded by RS2_FRAME_METADATA_FRAME_EMITTER_MODE
        depth_sensor.register_metadata(RS2_FRAME_METADATA_EXPOSURE_PRIORITY, make_attribute_parser(&md_depth_control::exposure_priority, md_depth_control_attributes::exposure_priority_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_EXPOSURE_ROI_LEFT, make_attribute_parser(&md_depth_control::exposure_roi_left, md_depth_control_attributes::roi_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_EXPOSURE_ROI_RIGHT, make_attribute_parser(&md_depth_control::exposure_roi_right, md_depth_control_attributes::roi_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_EXPOSURE_ROI_TOP, make_attribute_parser(&md_depth_control::exposure_roi_top, md_depth_control_attributes::roi_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_EXPOSURE_ROI_BOTTOM, make_attribute_parser(&md_depth_control::exposure_roi_bottom, md_depth_control_attributes::roi_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_EMITTER_MODE, make_attribute_parser(&md_depth_control::emitterMode, md_depth_control_attributes::emitter_mode_attribute, md_prop_offset));
        depth_sensor.register_metadata(RS2_FRAME_METADATA_FRAME_LED_POWER, make_attribute_parser(&md_depth_control::ledPower, md_depth_control_attributes::led_power_attribute, md_prop_offset));

        // Embedded-filters bitmask: make_always_enabled_param_parser has no flags-bit check, so FW
        // older than this gate would report the field as supported and return garbage bytes.
        bool registers_dpp_filters = d5x5_family_pids.count( _pid )
            || _pid == ds::D585_LEGACY_PID
            || ( _pid == ds::D555_PID && ! _is_mipi_device );
        auto dpp_filters_min_fw = firmware_version( "7.58.45911.14188" );
        if( registers_dpp_filters && _fw_version >= dpp_filters_min_fw )
        {
            depth_sensor.register_metadata(RS2_FRAME_METADATA_EMBEDDED_FILTERS, make_always_enabled_param_parser(&md_depth_control::embedded_filters, md_prop_offset));
        }

        // md_configuration - will be used for internal validation only
        md_prop_offset = metadata_raw_mode_offset + offsetof(md_depth_mode, depth_y_mode) + offsetof(md_depth_y_normal_mode, intel_configuration);

        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_HW_TYPE, make_attribute_parser(&md_configuration::hw_type, md_configuration_attributes::hw_type_attribute, md_prop_offset));
        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_SKU_ID, make_attribute_parser(&md_configuration::sku_id, md_configuration_attributes::sku_id_attribute, md_prop_offset));
        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_FORMAT, make_attribute_parser(&md_configuration::format, md_configuration_attributes::format_attribute, md_prop_offset));
        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_WIDTH, make_attribute_parser(&md_configuration::width, md_configuration_attributes::width_attribute, md_prop_offset));
        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_HEIGHT, make_attribute_parser(&md_configuration::height, md_configuration_attributes::height_attribute, md_prop_offset));
        depth_sensor.register_metadata((rs2_frame_metadata_value)RS2_FRAME_METADATA_ACTUAL_FPS,  std::make_shared<ds_md_attribute_actual_fps> ());

        depth_sensor.register_metadata(RS2_FRAME_METADATA_GPIO_INPUT_DATA, make_attribute_parser(&md_configuration::gpioInputData, md_configuration_attributes::gpio_input_data_attribute, md_prop_offset));

        // attributes of md_capture_timing
        md_prop_offset = metadata_raw_mode_offset + offsetof(md_depth_mode, depth_y_mode) + offsetof(md_depth_y_normal_mode, intel_configuration);

        depth_sensor.register_metadata(RS2_FRAME_METADATA_SEQUENCE_SIZE,
            make_attribute_parser(&md_configuration::sub_preset_info,
                md_configuration_attributes::sub_preset_info_attribute, md_prop_offset,
                [](const rs2_metadata_type& param) {
                    // bit mask and offset used to get data from bitfield
                    return (param & md_configuration::SUB_PRESET_BIT_MASK_SEQUENCE_SIZE)
                        >> md_configuration::SUB_PRESET_BIT_OFFSET_SEQUENCE_SIZE;
                }));

        depth_sensor.register_metadata(RS2_FRAME_METADATA_SEQUENCE_ID,
            make_attribute_parser(&md_configuration::sub_preset_info,
                md_configuration_attributes::sub_preset_info_attribute, md_prop_offset,
                [](const rs2_metadata_type& param) {
                    // bit mask and offset used to get data from bitfield
                    return (param & md_configuration::SUB_PRESET_BIT_MASK_SEQUENCE_ID)
                        >> md_configuration::SUB_PRESET_BIT_OFFSET_SEQUENCE_ID;
                }));

        depth_sensor.register_metadata(RS2_FRAME_METADATA_SEQUENCE_NAME,
            make_attribute_parser(&md_configuration::sub_preset_info,
                md_configuration_attributes::sub_preset_info_attribute, md_prop_offset,
                [](const rs2_metadata_type& param) {
                    // bit mask and offset used to get data from bitfield
                    return (param & md_configuration::SUB_PRESET_BIT_MASK_ID)
                        >> md_configuration::SUB_PRESET_BIT_OFFSET_ID;
                }));


        register_info(RS2_CAMERA_INFO_NAME, device_name);
        register_info(RS2_CAMERA_INFO_SERIAL_NUMBER, gvd_parsed_fields.optical_module_sn);
        register_info(RS2_CAMERA_INFO_FIRMWARE_UPDATE_ID, gvd_parsed_fields.optical_module_sn);
        register_info(RS2_CAMERA_INFO_FIRMWARE_VERSION, gvd_parsed_fields.fw_version);        
        register_info(RS2_CAMERA_INFO_PHYSICAL_PORT, group.uvc_devices.front().device_path);
        register_info(RS2_CAMERA_INFO_DEBUG_OP_CODE, std::to_string(static_cast<int>(d500_fw_cmd::GET_FW_LOGS)));
        std::string pid_hex_str = rsutils::string::from() << std::uppercase << rsutils::string::hexdump( _pid );
        register_info( RS2_CAMERA_INFO_PRODUCT_ID, pid_hex_str );
        register_info(RS2_CAMERA_INFO_PRODUCT_LINE, "D500");
        register_info(RS2_CAMERA_INFO_CAMERA_LOCKED, _is_locked ? "YES" : "NO");
        const std::string & dfu_path = group.uvc_devices.front().dfu_device_path;
        // Skip update_device registration when no DFU chardev was resolved; otherwise
        // the device advertises RS2_EXTENSION_UPDATE_DEVICE, viewer offers "Update
        // Firmware", and it fails at the ofstream with an empty path.
        if( _is_mipi_device && ! dfu_path.empty() )
        {
            register_info( RS2_CAMERA_INFO_DFU_DEVICE_PATH, dfu_path );
            _mipi_device = std::make_unique< d500_mipi_device >(
                dfu_path, _ds_device_common, _polling_error_handler );
        }

        if (_pid == D585S_PID)
        {
            register_info(RS2_CAMERA_INFO_SMCU_FW_VERSION, gvd_parsed_fields.safety_sw_suite_version);
        }
        register_connection_info( raw_depth_sensor->get_usb_specification() );

        register_info( RS2_CAMERA_INFO_IMU_TYPE, gvd_parsed_fields.imu_type );

        register_features();
        register_converters( depth_sensor );

        d500_auto_calibrated::add_depth_write_observer( [this]()
        {
            _coefficients_table_raw.reset();
            _new_calib_table_raw.reset();
            // _left_right_extrinsics is derived from _coefficients_table_raw (baseline in mm), but its own lazy<>
            // caches the computed rs2_extrinsics — without this reset, get_extrinsics(depth, right_ir) keeps
            // returning the pre-calibration baseline forever, even though the coefficients table cache is fresh.
            if( _left_right_extrinsics )
                _left_right_extrinsics->reset();
        } );
    }

    void d500_device::register_connection_info( platform::usb_spec usb_spec )
    {
        using namespace platform;

        if( usb_spec_names.count( usb_spec ) && ( usb_undefined != usb_spec ) )
        {
            std::string usb_spec_str = usb_spec_names.at( usb_spec );
            register_info( RS2_CAMERA_INFO_CONNECTION_TYPE, "USB" );
            register_info( RS2_CAMERA_INFO_USB_TYPE_DESCRIPTOR, usb_spec_str );
        }
        else // Backend fails to provide USB descriptor
        {
            if( _is_mipi_device )
            {
                register_info( RS2_CAMERA_INFO_CONNECTION_TYPE, "GMSL" );
                rsutils::version mipi_driver_version = platform::get_jetson_driver_version();
                if( mipi_driver_version.is_valid() )
                {
                    register_info( RS2_CAMERA_INFO_MIPI_DRIVER_VERSION, mipi_driver_version.to_string() );

                    // Log driver version only once across all devices
                    static bool logged = false;
                    if( ! logged )
                    {
                        LOG_INFO( "MIPI driver version detected: " << mipi_driver_version.to_string() );
                        logged = true;
                    }
                }
            }
            else
            {
                throw backend_exception( "Unsupported connection type" );
            }
        }
    }

    void d500_device::register_features()
    {
        register_feature( std::make_shared< amplitude_factor_feature >() );

        register_feature( std::make_shared< auto_exposure_roi_feature >( get_depth_sensor(), _hw_monitor ) );
    }

    static int32_t range_field( const std::vector< uint8_t > & raw )
    {
        int32_t value = 0;
        if( ! raw.empty() )
            std::memcpy( &value, raw.data(), std::min( raw.size(), sizeof( value ) ) );
        return value;
    }

    // A control the firmware does not publish answers with an all-zero range (V4L2) or fails the query
    // outright (WMF). Not every platform publishes the same set - e.g. no backlight compensation over GMSL.
    static bool is_published( const platform::control_range & range )
    {
        return range_field( range.min ) || range_field( range.max )
            || range_field( range.def ) || range_field( range.step );
    }

    // Both probes ask the hardware directly, so a control the firmware lacks never costs an option object
    // that is built only to be dropped.
    bool d500_device::is_xu_published( const std::shared_ptr< uvc_sensor > & ep, const platform::extension_unit & xu,
                                       uint8_t control, int size, rs2_option id, platform::control_range * range )
    {
        if( ! ep )
            return false;
        try
        {
            auto const published = ep->invoke_powered( [&]( platform::uvc_device & dev )
                                                       { return dev.get_xu_range( xu, control, size ); } );
            if( range )
                *range = published;
            return is_published( published );
        }
        catch( const std::exception & e )
        {
            if( id == RS2_OPTION_COUNT )  // an SDK-internal control, no option
                LOG_DEBUG( "XU control " << int( control ) << " not published: " << e.what() );
            else
                LOG_DEBUG( "Control " << id << " not published: " << e.what() );
            return false;
        }
    }

    bool d500_device::is_pu_published( const std::shared_ptr< uvc_sensor > & ep, const platform::processing_unit & pu,
                                       rs2_option id )
    {
        if( ! ep )
            return false;
        try
        {
            return is_published( ep->invoke_powered( [&]( platform::uvc_device & dev )
                                                     { return dev.get_pu_range( pu, id ); } ) );
        }
        catch( const std::exception & e )
        {
            LOG_DEBUG( "Control " << id << " not published: " << e.what() );
            return false;
        }
    }

    // A Mapping switch, or the stop of a stream, may still be draining on the camera worker, so a not-ready camera is
    // given until the deadline
    std::vector< uint8_t > d500_device::send_mux_command( const command & cmd, std::chrono::steady_clock::time_point deadline,
                                                          hwmon_response_type & response ) const
    {
        auto reply = _hw_monitor->send( cmd, &response );
        while( response == ds::d500_hwmon_response::SW_NOT_READY && std::chrono::steady_clock::now() < deadline )
        {
            std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
            reply = _hw_monitor->send( cmd, &response );
        }
        return reply;
    }

    // Off is "ensure off": a stream the camera does not know, or has no request for, is left alone. Sends the request
    // and does not wait for the camera to apply it, except for the stop of the pose.
    void d500_device::enable_muxed_stream( uint32_t stream_id, bool on, uint32_t width, uint32_t height, uint32_t fps, uint8_t format )
    {
        using namespace ds;
        hwmon_response_type response = d500_hwmon_response::SUCCESS;
        // The stop of the pose lasts until its tracker has stopped
        const bool pose_stop = ! on && stream_id == MUX_POSE_STREAM;
        const auto deadline = std::chrono::steady_clock::now() + ( pose_stop ? MUX_POSE_STOP_TIMEOUT : MUX_NOT_READY_TIMEOUT );
        std::vector< uint8_t > reply;
        auto send = [&]( uint32_t action, uint32_t enable, std::vector< uint8_t > profile = {} )
        {
            command cmd( MUX_CONTROL, MUX_CONTROL_VERSION, action, stream_id, enable );
            cmd.data = std::move( profile );
            reply = send_mux_command( cmd, deadline, response );
            d500_mux_state state{};
            // The profile, when sent, is echoed before the state
            if( reply.size() >= cmd.data.size() + sizeof( state ) )
                std::memcpy( &state, reply.data() + cmd.data.size(), sizeof( state ) );
            return state;
        };

        d500_mux_state state{};
        if( ! on )
        {
            if( ! query_muxed_stream( stream_id, state, deadline ) )
                LOG_DEBUG( "MUX stream " << stream_id << " is unknown to the camera; nothing to disable" );
            if( state.requested )
            {
                state = send( MUX_SET_ENABLE, 0 );
                if( state.requested || response != d500_hwmon_response::SUCCESS )
                    throw invalid_value_exception( rsutils::string::from() << "MUX stream " << stream_id
                                                                           << " disable rejected, error " << response );
            }
            if( pose_stop && state.applied )
                wait_for_pose_stop( deadline );
        }
        else if( stream_id == MUX_POSE_STREAM )
        {
            state = send( MUX_SET_ENABLE, 1 );
        }
        else
        {
            const uint64_t packed = ( uint64_t( format ) << 48 ) | ( uint64_t( width ) << 32 ) | ( uint64_t( height ) << 16 ) | fps;
            std::vector< uint8_t > profile( sizeof( packed ) );
            std::memcpy( profile.data(), &packed, sizeof( packed ) );
            state = send( MUX_ENABLE_WITH_PROFILE, 1, profile );
            // The camera echoes the profile it took; another one would stream data of another layout
            if( response == d500_hwmon_response::SUCCESS
                && ( reply.size() < profile.size() || ! std::equal( profile.begin(), profile.end(), reply.begin() ) ) )
            {
                try
                {
                    send( MUX_SET_ENABLE, 0 );
                }
                catch( const std::exception & e )
                {
                    LOG_ERROR( "MUX stream " << stream_id << " disable after a profile mismatch failed: " << e.what() );
                }
                throw invalid_value_exception( rsutils::string::from() << "MUX stream " << stream_id
                                                                       << " enable echoed another profile" );
            }
            // Camera firmware without the profile action serves Object Detection and Occupancy at 30 fps only
            if( ( response == d500_hwmon_response::COMMAND_NOT_SUPPORTED || response == d500_hwmon_response::ILLEGAL_SIZE )
                && ( stream_id == MUX_OBJECT_DETECTION_STREAM || stream_id == MUX_OCCUPANCY_STREAM ) && fps == 30 )
            {
                LOG_WARNING( "MUX stream " << stream_id << " profile action not supported by the camera; enabling it at its own 30 fps" );
                state = send( MUX_SET_ENABLE, 1 );
            }
        }
        if( on )
        {
            if( response != d500_hwmon_response::SUCCESS )
                throw invalid_value_exception( rsutils::string::from() << "MUX stream " << stream_id
                                                                       << " enable rejected, error " << response );
            if( ! state.requested )
                throw invalid_value_exception( rsutils::string::from() << "MUX stream " << stream_id
                                                                       << " enable returned requested 0" );
        }
        LOG_DEBUG( "MUX stream " << stream_id << " enable(" << on << "): requested " << state.requested << ", applied "
                                 << state.applied << ", capture active " << state.capture_active );
    }

    bool d500_device::query_muxed_stream( uint32_t stream_id, ds::d500_mux_state & state,
                                          std::chrono::steady_clock::time_point deadline ) const
    {
        using namespace ds;
        hwmon_response_type response = d500_hwmon_response::SUCCESS;
        auto const reply = send_mux_command( command( MUX_CONTROL, MUX_CONTROL_VERSION, MUX_GET_STATE, stream_id, 0 ), deadline, response );
        if( response == d500_hwmon_response::INVALID_PARAM || response == d500_hwmon_response::COMMAND_NOT_SUPPORTED )
            return false;
        if( response != d500_hwmon_response::SUCCESS || reply.size() < sizeof( state ) )
            throw invalid_value_exception( rsutils::string::from() << "MUX stream " << stream_id
                                                                   << " state query failed, error " << response );
        std::memcpy( &state, reply.data(), sizeof( state ) );
        return true;
    }

    platform::muxed_stream_enable d500_device::muxed_stream_enabler()
    {
        // Sensors outlive the device's HW monitor, so a close at teardown skips the camera command: the camera drops
        // the request itself once the capture closes
        return [this, alive = _is_alive]( uint32_t stream_id, bool on, const platform::stream_profile & p )
        {
            if( *alive )
                enable_muxed_stream( stream_id, on, 0, 0, p.fps );
        };
    }

    void d500_device::wait_for_pose_stop( std::chrono::steady_clock::time_point deadline ) const
    {
        while( std::chrono::steady_clock::now() < deadline )
        {
            try
            {
                ds::d500_mux_state state{};
                if( ! query_muxed_stream( ds::MUX_POSE_STREAM, state, deadline ) || ! state.applied )
                    return;
            }
            catch( const std::exception & e )
            {
                LOG_DEBUG( "Pose state while its tracker stops: " << e.what() );
            }
            std::this_thread::sleep_for( ds::MUX_POSE_STOP_POLL );
        }
        LOG_WARNING( "The pose tracker still runs " << ds::MUX_POSE_STOP_TIMEOUT.count() << " ms after its stop" );
    }

    std::vector< uint8_t > d500_device::read_profiles_xu() const
    {
        return {};
    }

    std::vector< uint8_t > d500_device::read_profiles_mux() const
    {
        using namespace ds;
        hwmon_response_type response;
        auto reply = _hw_monitor->send( command( MUX_CONTROL, MUX_CONTROL_VERSION, MUX_GET_PROFILES, 0, 0 ), &response );
        if( response == d500_hwmon_response::COMMAND_NOT_SUPPORTED || response == d500_hwmon_response::ILLEGAL_SIZE )
        {
            if( _profiles_supported.exchange( false ) )  // report only the streams the SDK opened from now on
                LOG_INFO( "The camera FW has no GET_PROFILES" );
            return {};
        }
        if( response != d500_hwmon_response::SUCCESS )
            throw invalid_value_exception( rsutils::string::from() << "GET_PROFILES failed, error " << response );
        return reply;  // the HW monitor strips the 0xC0 opcode echo
    }

    std::vector< ds::d500_stream_record > d500_device::read_running_profiles() const
    {
        if( ! _profiles_supported )
            return {};
        return ds::parse_stream_records( _is_mipi_device ? read_profiles_mux() : read_profiles_xu() );
    }

    // The profile a GET_PROFILES record runs; false if it is not applied, or its stream or format code is unknown
    static bool record_profile( const ds::d500_stream_record & r, stream_profile & profile )
    {
        auto const known = std::find_if( std::begin( ds::STREAMS ), std::end( ds::STREAMS ), [&]( const ds::d500_stream & s ) { return s.id == r.stream_id; } );
        if( r.state != ds::STREAM_APPLIED || known == std::end( ds::STREAMS ) || r.format >= ds::FORMATS_PER_STREAM )
            return false;
        profile = { known->formats[r.format], known->stream, 0, r.width, r.height, r.fps };
        return true;
    }

    void d500_device::wait_for_streams( const stream_profiles & profiles ) const
    {
        rsutils::time::timer const timeout( ds::STREAMS_START_TIMEOUT );
        while( _profiles_supported && ! timeout.has_expired() )
        {
            try
            {
                auto const records = read_running_profiles();
                auto const runs = [&]( const std::shared_ptr< stream_profile_interface > & p ) {
                    stream_profile running;
                    return p->get_stream_type() == RS2_STREAM_POSE  // the camera reports no Pose record
                        || std::any_of( records.begin(), records.end(), [&]( const ds::d500_stream_record & r ) { return record_profile( r, running ) && running.stream == p->get_stream_type(); } );
                };
                if( std::all_of( profiles.begin(), profiles.end(), runs ) )
                    return;
            }
            catch( const std::exception & e )
            {
                LOG_DEBUG( "GET_PROFILES while waiting for the opened streams: " << e.what() );
            }
            std::this_thread::sleep_for( ds::STREAMS_START_POLL );
        }
        if( _profiles_supported )
            LOG_WARNING( "The camera does not run the opened streams " << ds::STREAMS_START_TIMEOUT.count() << " ms after their open" );
    }

    sensor_interface::stream_profiles d500_device::camera_active_streams( const sensor_interface & sensor ) const
    {
        auto result = sensor.get_active_streams();
        for( auto const & r : read_running_profiles() )
        {
            stream_profile running;
            if( ! record_profile( r, running ) )
                continue;
            for( auto const & sp : sensor.get_stream_profiles() )  // a record of another sensor's stream matches none of this one's profiles
            {
                auto const profile = to_profile( sp.get() );
                running.index = profile.index;  // a record has no stream index; dual RGB runs Color 1 or 2
                if( profile == running )
                {
                    if( std::find( result.begin(), result.end(), sp ) == result.end() )
                        result.push_back( sp );
                    break;
                }
            }
        }
        return result;
    }

    d500_depth_sensor::stream_profiles d500_depth_sensor::get_camera_active_streams() const
    {
        return _owner->camera_active_streams( *this );
    }

    void d500_device::register_dpp_embedded_filters()
    {
        // MIPI publishes these CIDs later than USB. Older firmware on either transport ignores
        // the composite protocol entirely, so we skip registration below the transport's gate.
        const auto min_fw = _is_mipi_device
            ? firmware_version( "7.58.46315.15221" )
            : firmware_version( "7.58.45911.14188" );
        if( _fw_version < min_fw )
            return;
        auto & depth_sensor = dynamic_cast< d500_depth_sensor & >( get_depth_sensor() );
        register_feature( std::make_shared< decimation_filter_feature >( depth_sensor, _is_mipi_device ) );
        register_feature( std::make_shared< temporal_filter_feature >( depth_sensor, _is_mipi_device ) );
        if( _fw_version >= icr_filter_feature::MIN_FW )
            register_feature( std::make_shared< icr_filter_feature >( *this, depth_sensor, _is_mipi_device ) );
    }

    void d500_device::register_converters( synthetic_sensor & depth_sensor )
    {
        depth_sensor.register_processing_block( processing_block_factory::create_id_pbf(RS2_FORMAT_Z16, RS2_STREAM_DEPTH) );

        depth_sensor.register_processing_block( { {RS2_FORMAT_Y8I} },
                                                { {RS2_FORMAT_Y8, RS2_STREAM_INFRARED, 1} , {RS2_FORMAT_Y8, RS2_STREAM_INFRARED, 2} },
                                                []() { return std::make_shared<y8i_to_y8y8>(); } ); // L+R

        depth_sensor.register_processing_block( { RS2_FORMAT_Y16I },
                                                { {RS2_FORMAT_Y16, RS2_STREAM_INFRARED, 1}, {RS2_FORMAT_Y16, RS2_STREAM_INFRARED, 2} },
                                                []() {return std::make_shared<y16i_10msb_to_y16y16>(); } );

        
        depth_sensor.register_processing_block( { { RS2_FORMAT_W10 } },
                                                { { RS2_FORMAT_RAW10, RS2_STREAM_INFRARED, 1 } },
                                                []() { return std::make_shared< w10_converter >( RS2_FORMAT_RAW10 ); } );
        depth_sensor.register_processing_block( { { RS2_FORMAT_W10 } },
                                                { { RS2_FORMAT_Y10BPACK, RS2_STREAM_INFRARED, 1 } },
                                                []() { return std::make_shared< w10_converter >( RS2_FORMAT_Y10BPACK ); } );
    }


    platform::usb_spec d500_device::get_usb_spec() const
    {
        if(!supports_info(RS2_CAMERA_INFO_USB_TYPE_DESCRIPTOR))
            return platform::usb_undefined;
        auto str = get_info(RS2_CAMERA_INFO_USB_TYPE_DESCRIPTOR);
        for (auto u : platform::usb_spec_names)
        {
            if (u.second.compare(str) == 0)
                return u.first;
        }
        return platform::usb_undefined;
    }


    double d500_device::get_device_time_ms()
    {
        //// TODO: Refactor the following query with an extension.
        //if (dynamic_cast<const platform::playback_backend*>(&(get_context()->get_backend())) != nullptr)
        //{
        //    throw not_implemented_exception("device time not supported for backend.");
        //}

        if (!_hw_monitor)
            throw wrong_api_call_sequence_exception("_hw_monitor is not initialized yet");

        command cmd(ds::MRD, ds::REGISTER_CLOCK_0, ds::REGISTER_CLOCK_0 + 4);
        auto res = _hw_monitor->send(cmd);

        if (res.size() < sizeof(uint32_t))
        {
            LOG_DEBUG("size(res):" << res.size());
            throw std::runtime_error("Not enough bytes returned from the firmware!");
        }
        uint32_t dt = *(uint32_t*)res.data();
        double ts = dt * MICROSEC_TO_MILLISEC;
        return ts;
    }

    command d500_device::get_firmware_logs_command() const
    {
        return command{ ds::GET_FW_LOGS };
    }

    bool d500_device::check_symmetrization_enabled() const
    {
        // The following try catch block has been added to avoid
        // device's constructor failure for users working with new librealsense
        // version and old fw version (which would not have the stream pipe config table)
        // Only the content of the try statements should be kept, after some time.
        try
        {
            using namespace ds;
            command cmd(GET_HKR_CONFIG_TABLE,
                static_cast<int>(d500_calib_location::d500_calib_ram_memory),
                static_cast<int>(d500_calibration_table_id::stream_pipe_config_id),
                static_cast<int>(d500_calib_type::d500_calib_dynamic));
            auto res = _hw_monitor->send(cmd);
       
            if (res.size() != sizeof(d500_stream_pipe_config_table))
                throw invalid_value_exception("Stream Config table has unexpected length");
            auto stream_pipe_config_table = check_calib<d500_stream_pipe_config_table>(res);
            return stream_pipe_config_table->is_depth_symmetrization_enabled == 1;
        }
        catch (...)
        {
            command cmd{ ds::MRD, 0x80000004, 0x80000008 };
            auto res = _hw_monitor->send(cmd);
            uint32_t val = *reinterpret_cast<uint32_t*>(res.data());
            return val == 1;
        }
    }
    
    void d500_device::get_gvd_details(const std::vector<uint8_t>& gvd_buff, ds::d500_gvd_parsed_fields* parsed_fields) const
    {
        using namespace ds::d500_gvd_offsets;
        parsed_fields->gvd_version[0] = *reinterpret_cast<const uint8_t*>(gvd_buff.data() + version_offset);
        parsed_fields->gvd_version[1] = *reinterpret_cast<const uint8_t*>(gvd_buff.data() + version_offset + sizeof(uint8_t));

        parsed_fields->payload_size = *reinterpret_cast<const uint32_t*>(gvd_buff.data() + payload_size_offset);
        parsed_fields->crc32 = *reinterpret_cast<const uint32_t*>(gvd_buff.data() + crc32_offset);
        parsed_fields->optical_module_sn = _hw_monitor->get_module_serial_string(gvd_buff, optical_module_serial_offset);
        parsed_fields->mb_module_sn = _hw_monitor->get_module_serial_string(gvd_buff, mb_module_serial_offset);
        parsed_fields->fw_version = _hw_monitor->get_firmware_version_string<uint16_t>(gvd_buff, fw_version_offset, 4, false);
        if (_pid == ds::D585S_PID)
        {
            parsed_fields->safety_sw_suite_version = _hw_monitor->get_firmware_version_string<uint8_t>(gvd_buff, safety_sw_suite_version_offset, 4, false);
        }

        constexpr size_t gvd_header_size = 8;
        auto gvd_payload_data = gvd_buff.data() + gvd_header_size;
        auto computed_crc = rsutils::number::calc_crc32( gvd_payload_data, parsed_fields->payload_size );
        LOG_DEBUG( "D500 GVD version is: " << static_cast< int >( parsed_fields->gvd_version[0] ) << "."
                                           << static_cast< int >( parsed_fields->gvd_version[1] )
                                           << "\n\tD500 GVD payload_size is: " << parsed_fields->payload_size );

        if( computed_crc != parsed_fields->crc32 )
        {
            LOG_ERROR( "CRC mismatch in D500 GVD - received CRC = "
                << parsed_fields->crc32 << ", computed CRC = " << computed_crc );
        }

    }

    void d500_device::set_imu_type( const std::vector< uint8_t > & gvd_buf, ds::d500_gvd_parsed_fields * parsed_fields )
    {
        // setting imu type in gvd parsed fields
        if ((_device_capabilities & ds::ds_caps::CAP_IMU_SENSOR) == ds::ds_caps::CAP_IMU_SENSOR)
        {
            const char * imu_type_char = reinterpret_cast< const char * >( gvd_buf.data() + ds::d500_gvd_offsets::imu_type );
            parsed_fields->imu_type.assign( imu_type_char, strnlen( imu_type_char, 8 ) );
        }
        else
            parsed_fields->imu_type = "IMU_Unknown";

        // updating device capabilities based on imu type
        if(parsed_fields->imu_type == "BMI055")
            _device_capabilities |= ds::ds_caps::CAP_BMI_055;
        else if (parsed_fields->imu_type == "BMI085")
            _device_capabilities |= ds::ds_caps::CAP_BMI_085;
        else if( parsed_fields->imu_type == "BMI088" )
            _device_capabilities |= ds::ds_caps::CAP_BMI_088;
    }
}
