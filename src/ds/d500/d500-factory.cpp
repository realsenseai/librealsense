// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2022 RealSense, Inc. All Rights Reserved.

#include "device.h"
#include "image.h"
#include "metadata-parser.h"

#include <src/core/matcher-factory.h>
#include <src/proc/color-formats-converter.h>
#include <src/core/advanced_mode.h>
#include <src/eth-config-device.h>

#include "d500-info.h"
#include "d500-private.h"
#include "ds/ds-options.h"
#include "ds/ds-timestamp.h"
#include "d500-active.h"
#include "d500-color.h"
#include "d500-dual-color.h"
#include "d500-motion.h"
#include "d500-safety.h"
#include "d500-depth-mapping.h"
#include "d500-perception.h"
#include "d500-nn-loader.h"
#include "sync.h"
#include <src/ds/ds-thermal-monitor.h>
#include <src/ds/d500/d500-options.h>
#include <src/ds/d500/d500-auto-calibration.h>
#include <src/ds/features/decimation-filter-feature.h>
#include <src/ds/features/temporal-filter-feature.h>
#include <src/ds/features/icr-filter-feature.h>

#include <src/platform/platform-utils.h>

#include "firmware_logger_device.h"
#include "device-calibration.h"

#include <rsutils/string/hexdump.h>
using rsutils::string::hexdump;

#include <mutex>
#include <chrono>
#include <vector>
#include <iterator>
#include <cstddef>


namespace librealsense
{
    std::shared_ptr< matcher > create_default_matcher( std::vector < std::shared_ptr< stream_interface > > const & streams )
    {
        // Create default matcher for all non-null streams
        std::vector< stream_interface * > streams_to_match;
        for( auto stream : streams )
        {
            if( stream )
                streams_to_match.push_back( stream.get() );
        }
        return matcher_factory::create( RS2_MATCHER_DEFAULT, streams_to_match );
    }

    // default d500 device
    // used only as fallback for partial device creation when enabled by config
    class rs500_device
        : public d500_device
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs500_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );
        }

        std::shared_ptr< matcher > create_matcher( const frame_holder & frame ) const override
        {
            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream };
            return create_default_matcher( streams );
        }

        std::vector< tagged_profile > get_profiles_tags() const override
        {
            std::vector< tagged_profile > tags;

            auto usb_spec = get_usb_spec();
            if( usb_spec >= platform::usb3_type || usb_spec == platform::usb_undefined )
            {
                tags.push_back( { RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 30,profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
                tags.push_back( { RS2_STREAM_INFRARED, 1, 1280, 720, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
                tags.push_back( { RS2_STREAM_INFRARED, 2, 1280, 720, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET } );
            }
            else
            {
                tags.push_back( { RS2_STREAM_DEPTH, -1, 640, 480, RS2_FORMAT_Z16, 15, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
                tags.push_back( { RS2_STREAM_INFRARED, 1, 640, 480, RS2_FORMAT_RGB8, 15, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
                tags.push_back( { RS2_STREAM_INFRARED, 2, 640, 480, RS2_FORMAT_RGB8, 15, profile_tag::PROFILE_TAG_SUPERSET } );
            }

            return tags;
        };
    };


    void add_motion_streams( const std::shared_ptr< ds_motion_common > & motion_common,
                             std::vector< std::shared_ptr< librealsense::stream_interface > > & streams )
    {
        if( motion_common )
        {
            streams.push_back( motion_common->get_accel_stream() );
            streams.push_back( motion_common->get_gyro_stream() );
        }
    }

    // D585 or D535, dual color variant. No dedicated color sensor.
    class rs5x5_device
        : public d500_active
        , public d500_motion
        , public d500_dual_color
        , public d500_perception
        , public d500_nn_loader
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs5x5_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_motion( dev_info )
            , d500_dual_color( dev_info )
            , d500_perception( dev_info )
            , d500_nn_loader( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );

            register_dpp_embedded_filters();

            // Dual-RGB rectification toggle. Depth and both color streams share the depth sensor here,
            // so its streaming state gates the option.
            if( ( get_pid() == ds::D585_2C_PID || get_pid() == ds::D585_2C_PROTO_PID )
                && d500_device::_fw_version >= firmware_version( _is_mipi_device ? "7.59.46610.16541" : "7.58.46064.14668" ) )
            {
                auto rectification = std::make_shared< dual_rgb_rectification_option >( d500_device::_hw_monitor,
                                                                                        get_raw_depth_sensor() );
                try
                {
                    // FW keeps the setting across SDK restarts and offers no read command, so write the
                    // default once to keep the reported value in sync with the device.
                    rectification->set( rectification->get_range().def );
                }
                catch( const std::exception & e )
                {
                    LOG_WARNING( "Dual RGB rectification not available: " << e.what() );
                    rectification.reset();
                }
                if( rectification )
                    get_depth_sensor().register_option( RS2_OPTION_DUAL_RGB_RECTIFICATION, rectification );
            }
        }

        std::shared_ptr<matcher> create_matcher(const frame_holder& frame) const override
        {

            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream,
                                                                           _color_stream_1, _color_stream_2,
                                                                           _object_detection_stream };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        // Color may run at a resolution of its own, shared by both color streams; every stream shares the frame rate.
        bool contradicts( const stream_profile_interface * a, const std::vector< stream_profile > & others ) const override
        {
            bool const a_is_color = a->get_stream_type() == RS2_STREAM_COLOR;
            std::vector< stream_profile > same_group;
            for( auto & sp : others )
            {
                if( ( sp.stream == RS2_STREAM_COLOR ) == a_is_color )
                    same_group.push_back( sp );
                else if( a->get_framerate() != 0 && sp.fps != 0 && a->get_framerate() != sp.fps )
                    return true;
            }
            return device::contradicts( a, same_group );
        }

        // On Windows, starting the IMU after the depth sensor was opened stops one of its video streams unless all
        // run at 1280x720@30, so each sensor starts before the next one opens. Linux streams fine either way.
        bool start_sensors_when_opened() const override { return true; }

        std::vector<tagged_profile> get_profiles_tags() const override
        {
            std::vector<tagged_profile> tags;

            // The shared-imager default is 25 fps on USB; MIPI publishes no 25 fps profiles, so 30 there.
            // MIPI also requires accel and gyro at equal fps, USB uses 100 for accel.
            int video_fps = _is_mipi_device ? 30 : 25;
            int accel_fps = _is_mipi_device ? static_cast< int >( odr::IMU_FPS_200 ) : static_cast< int >( odr::IMU_FPS_100 );

            tags.push_back({ RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, video_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, video_fps, profile_tag::PROFILE_TAG_SUPERSET });
            tags.push_back({ RS2_STREAM_COLOR, 1, 1280, 720, RS2_FORMAT_RGB8, video_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_COLOR, 2, 1280, 720, RS2_FORMAT_RGB8, video_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_200, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, accel_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_OBJECT_DETECTION, -1, -1, -1, RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET });
            d500_depth_mapping::add_profile_tag_if_active( tags );

            return tags;
        };
    };


    // D585 or D535 with dedicated color sensor. Can be with IR filter on lens or without.
    class rs5x5_dedicated_color_device
        : public d500_active
        , public d500_color
        , public d500_motion
        , public d500_perception
        , public d500_nn_loader
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs5x5_dedicated_color_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_NV12 )
            , d500_motion( dev_info )
            , d500_perception( dev_info )
            , d500_nn_loader( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );

            register_dpp_embedded_filters();
        }

        std::shared_ptr<matcher> create_matcher(const frame_holder& frame) const override
        {

            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream, _color_stream,
                                                                           _object_detection_stream };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector<tagged_profile> get_profiles_tags() const override
        {
            std::vector<tagged_profile> tags;

            // MIPI requires accel and gyro at equal fps, USB uses 100 for accel.
            int gyro_fps = static_cast< int >( odr::IMU_FPS_200 );
            int accel_fps = _is_mipi_device ? static_cast< int >( odr::IMU_FPS_200 ) : static_cast< int >( odr::IMU_FPS_100 );

            tags.push_back({ RS2_STREAM_COLOR, -1, 1280, 720, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, 30, profile_tag::PROFILE_TAG_SUPERSET });
            tags.push_back({ RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, gyro_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, accel_fps, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_OBJECT_DETECTION, -1, -1, -1, RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET });
            d500_depth_mapping::add_profile_tag_if_active( tags );

            return tags;
        };
    };


    // Extended 2C USB POC: MI0 retains Depth/IR and Dual Color 1/2.
    // Dedicated Color 0 uses EP12; PD keeps EP13 and Mapping is disabled.
    class rs5x5_rgb_concurrency_device
        : public d500_active
        , public d500_color
        , public d500_motion
        , public d500_dual_color
        , public d500_object_detection
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs5x5_rgb_concurrency_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_NV12 )
            , d500_motion( dev_info )
            , d500_dual_color( dev_info )
            , d500_object_detection( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device(
                  dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );

            register_dpp_embedded_filters();

            if( d500_device::_fw_version >= firmware_version( "7.58.46064.14668" ) )
            {
                auto rectification = std::make_shared< dual_rgb_rectification_option >(
                    d500_device::_hw_monitor, get_raw_depth_sensor() );
                try
                {
                    rectification->set( rectification->get_range().def );
                }
                catch( const std::exception & e )
                {
                    LOG_WARNING( "Dual RGB rectification not available: " << e.what() );
                    rectification.reset();
                }
                if( rectification )
                    get_depth_sensor().register_option(
                        RS2_OPTION_DUAL_RGB_RECTIFICATION, rectification );
            }
        }

        std::shared_ptr< matcher > create_matcher( const frame_holder & frame ) const override
        {
            std::vector< std::shared_ptr< stream_interface > > streams = {
                _depth_stream,
                _left_ir_stream,
                _right_ir_stream,
                _color_stream,
                _color_stream_1,
                _color_stream_2,
                _object_detection_stream,
            };
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector< tagged_profile > get_profiles_tags() const override
        {
            std::vector< tagged_profile > tags = {
                { RS2_STREAM_COLOR, 0, 1280, 720, RS2_FORMAT_RGB8, 30,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                // Retain the USB 2C base's default cadence; Dedicated is independent.
                { RS2_STREAM_COLOR, 1, 1280, 720, RS2_FORMAT_RGB8, 25,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_COLOR, 2, 1280, 720, RS2_FORMAT_RGB8, 25,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 25,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, 25,
                  profile_tag::PROFILE_TAG_SUPERSET },
                { RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F,
                  static_cast< int >( odr::IMU_FPS_200 ),
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F,
                  static_cast< int >( odr::IMU_FPS_100 ),
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
            };
            tags.push_back( { RS2_STREAM_OBJECT_DETECTION, -1, -1, -1,
                              RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET } );
            return tags;
        }
    };

    // Independent Prototype SKU: regular 3C Middle plus appended Stereo RGB.
    class rs5x5_trio_device
        : public d500_active
        , public d500_color
        , public d500_motion
        , public d500_dual_color
        , public d500_object_detection
        , public d500_nn_loader
        , public d500_depth_mapping
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs5x5_trio_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_NV12 )
            , d500_motion( dev_info )
            , d500_dual_color( dev_info )
            , d500_object_detection( dev_info )
            , d500_nn_loader( dev_info )
            , d500_depth_mapping( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device(
                  dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );

            register_dpp_embedded_filters();

            if( d500_device::_fw_version >= firmware_version( "7.58.46064.14668" ) )
            {
                auto rectification = std::make_shared< dual_rgb_rectification_option >(
                    d500_device::_hw_monitor, get_raw_depth_sensor() );
                if( rectification )
                    get_depth_sensor().register_option(
                        RS2_OPTION_DUAL_RGB_RECTIFICATION, rectification );
            }
        }

        std::shared_ptr< matcher > create_matcher( const frame_holder & frame ) const override
        {
            std::vector< std::shared_ptr< stream_interface > > streams = {
                _depth_stream,
                _left_ir_stream,
                _right_ir_stream,
                _color_stream,
                _color_stream_1,
                _color_stream_2,
                _object_detection_stream,
            };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector< tagged_profile > get_profiles_tags() const override
        {
            std::vector< tagged_profile > tags = {
                { RS2_STREAM_COLOR, 0, 1280, 720, RS2_FORMAT_RGB8, 30,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                // Stereo profiles retain current 2C cadence; Middle is independent.
                { RS2_STREAM_COLOR, 1, 1280, 720, RS2_FORMAT_RGB8, 25,
                  profile_tag::PROFILE_TAG_SUPERSET },
                { RS2_STREAM_COLOR, 2, 1280, 720, RS2_FORMAT_RGB8, 25,
                  profile_tag::PROFILE_TAG_SUPERSET },
                { RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 30,
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, 30,
                  profile_tag::PROFILE_TAG_SUPERSET },
                { RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F,
                  static_cast< int >( odr::IMU_FPS_200 ),
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
                { RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F,
                  static_cast< int >( odr::IMU_FPS_100 ),
                  profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT },
            };
            tags.push_back( { RS2_STREAM_OBJECT_DETECTION, -1, -1, -1,
                              RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET } );
            d500_depth_mapping::add_profile_tag_if_active( tags );
            return tags;
        }
    };


    class rs585_legacy_device // Used for demo to customers. D585S without the safety.
        : public d500_active
        , public d500_color
        , public d500_motion
        , public d500_perception
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs585_legacy_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_M420 )
            , d500_motion( dev_info )
            , d500_perception( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );

            register_dpp_embedded_filters();
        }

        std::shared_ptr<matcher> create_matcher(const frame_holder& frame) const override
        {

            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream, _color_stream,
                                                                           _object_detection_stream };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector<tagged_profile> get_profiles_tags() const override
        {
            std::vector<tagged_profile> tags;

            tags.push_back({ RS2_STREAM_COLOR, -1, 1280, 720, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, 30, profile_tag::PROFILE_TAG_SUPERSET });
            tags.push_back({ RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_200, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_100, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT });
            tags.push_back({ RS2_STREAM_OBJECT_DETECTION, -1, -1, -1, RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET });
            d500_depth_mapping::add_profile_tag_if_active( tags );

            return tags;
        };
    };
    

    // Local to this translation unit; method bodies kept inline to match sibling classes
    // in this file (rs555_device, rs585_legacy_device, etc.).
    class rs585s_device
        : public d500_active
        , public d500_color
        , public d500_safety
        , public d500_depth_mapping
        , public d500_motion
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
    {
    public:
        rs585s_device( std::shared_ptr< const d500_info > const & dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_M420 )
            , d500_safety( dev_info )
            , d500_depth_mapping( dev_info )
            , d500_motion( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            ds_advanced_mode_base::initialize_advanced_mode( this );
            set_advanced_mode_device( this );

            std::map< int, std::string > versions;
            versions[0] = get_info( RS2_CAMERA_INFO_FIRMWARE_VERSION );
            versions[1] = get_info( RS2_CAMERA_INFO_SMCU_FW_VERSION );
            set_expected_source_versions( std::move( versions ) );

            // Note - requirement to gate depth options was removed to allow validation checks. Gated by FW only.
            // This should be last as we wish to protect the depth options setting when not in service safety mode
            // d500_safety::gate_depth_options();
        }

        std::shared_ptr<matcher> create_matcher(const frame_holder& frame) const override
        {
            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream, _color_stream,
                                                                           _safety_stream };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector<tagged_profile> get_profiles_tags() const override
        {
            std::vector<tagged_profile> tags;

            tags.push_back( { RS2_STREAM_COLOR, -1, 1280, 720, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_DEPTH, -1, 1280, 720, RS2_FORMAT_Z16, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_INFRARED, -1, 1280, 720, RS2_FORMAT_Y8, 30, profile_tag::PROFILE_TAG_SUPERSET } );
            tags.push_back( { RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_200, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_100, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            d500_depth_mapping::add_profile_tag_if_active( tags );

            return tags;
        };

        // FW-side decimation lets pipeline auto-complete depth and IR at different
        // resolutions from the same sensor; only fps must agree.
        bool contradicts( const stream_profile_interface * a, const std::vector< stream_profile > & others ) const override
        {
            if( dynamic_cast< const video_stream_profile_interface * >( a ) )
            {
                for( auto request : others )
                {
                    if( a->get_framerate() != 0 && request.fps != 0 && ( a->get_framerate() != request.fps ) )
                        return true;
                }
            }
            return false;
        }
    };
    

    class rs555_device
        : public d500_active
        , public d500_color
        , public d500_motion
        , public d500_perception
        , public ds_advanced_mode_base
        , public extended_firmware_logger_device
        , public eth_config_device
    {
    public:
        rs555_device( std::shared_ptr< const d500_info > dev_info )
            : device( dev_info )
            , backend_device( dev_info )
            , d500_device( dev_info )
            , d500_active( dev_info )
            , d500_color( dev_info, RS2_FORMAT_YUYV )
            , d500_motion( dev_info )
            , d500_perception( dev_info )
            , ds_advanced_mode_base()
            , extended_firmware_logger_device( dev_info, d500_device::_hw_monitor, get_firmware_logs_command() )
        {
            eth_config_device::init( static_cast< debug_interface * >( this ) );
            ds_advanced_mode_base::initialize_advanced_mode( this );

            auto & depth_sensor = get_depth_sensor();
            group_multiple_fw_calls(depth_sensor, [&]()
            {
                auto thermal_compensation_toggle = std::make_shared< d500_thermal_compensation_option >( d500_device::_hw_monitor );

                // Monitoring SOC PVT (not OHM) because it correlates to D400 ASIC temperature and we keep the model the same.
                auto temperature_sensor = depth_sensor.get_option_handler( RS2_OPTION_SOC_PVT_TEMPERATURE );

                _thermal_monitor = std::make_shared< ds_thermal_monitor >( temperature_sensor, thermal_compensation_toggle );

                depth_sensor.register_option( RS2_OPTION_THERMAL_COMPENSATION,
                                              std::make_shared< thermal_compensation >( _thermal_monitor, thermal_compensation_toggle ) );
            } );  // group_multiple_fw_calls

            // Decimation Filter DPP composite option - D555 only.
            if( d500_device::_fw_version >= firmware_version( "7.58.39807.10573" ) )
            {
                register_feature( std::make_shared< decimation_filter_feature >(
                    dynamic_cast< d500_depth_sensor & >( depth_sensor ), _is_mipi_device ) );
            }

            // Temporal Filter DPP composite option - D555 only, same FW gate as Decimation
            // above (same protocol family, introduced together on this SKU).
            if( d500_device::_fw_version >= firmware_version( "7.58.39807.10573" ) )
            {
                register_feature( std::make_shared< temporal_filter_feature >(
                    dynamic_cast< d500_depth_sensor & >( depth_sensor ), _is_mipi_device ) );
            }

            // Improved Close Range Control composite option - D555 only, same FW gate as
            // above. Formerly the scalar "Improved Close Range Depth" (now retired).
            if( d500_device::_fw_version >= firmware_version( "7.58.45911.14188" ) )
            {
                register_feature( std::make_shared< icr_filter_feature >(
                    *this, dynamic_cast< d500_depth_sensor & >( depth_sensor ), _is_mipi_device ) );
            }
        }

        std::shared_ptr<matcher> create_matcher(const frame_holder& frame) const override
        {

            std::vector< std::shared_ptr< stream_interface > > streams = { _depth_stream, _left_ir_stream, _right_ir_stream, _color_stream,
                                                                           _object_detection_stream };
            d500_depth_mapping::add_streams_if_active( streams );
            add_motion_streams( _ds_motion_common, streams );
            return create_default_matcher( streams );
        }

        std::vector< tagged_profile > get_profiles_tags() const override
        {
            std::vector< tagged_profile > tags;

            tags.push_back( { RS2_STREAM_COLOR, -1, 896, 504, RS2_FORMAT_RGB8, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_DEPTH, -1, 896, 504, RS2_FORMAT_Z16, 30, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_INFRARED, -1, 896, 504, RS2_FORMAT_Y8, 30, profile_tag::PROFILE_TAG_SUPERSET } );
            tags.push_back( { RS2_STREAM_GYRO, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_200, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back( { RS2_STREAM_ACCEL, -1, 0, 0, RS2_FORMAT_MOTION_XYZ32F, (int)odr::IMU_FPS_100, profile_tag::PROFILE_TAG_SUPERSET | profile_tag::PROFILE_TAG_DEFAULT } );
            tags.push_back({ RS2_STREAM_OBJECT_DETECTION, -1, -1, -1, RS2_FORMAT_Y8, -1, profile_tag::PROFILE_TAG_SUPERSET });
            d500_depth_mapping::add_profile_tag_if_active( tags );

            return tags;
        };
    };


    template< class Device >
    static std::shared_ptr< device_interface > make_rgb_device(
        std::shared_ptr< const d500_info > const & info )
    {
        auto result = std::make_shared< Device >( info );
        result->attach_rgb_session();
        return result;
    }

    std::shared_ptr< device_interface > d500_info::create_device()
    {
        using namespace ds;

        if( _group.uvc_devices.empty() )
            throw std::runtime_error("Depth Camera not found!");

        auto dev_info = std::dynamic_pointer_cast< const d500_info >( shared_from_this() );

        auto pid = _group.uvc_devices.front().pid;
        // A malformed Trio layout must not turn into an apparently supported partial 3C device.
        if( ds::is_trio_rgb_pid( pid ) )
            ds::trio_rgb_control_interfaces( _group.uvc_devices );

        try
        {
            if( ds::is_trio_rgb_pid( pid ) )
                return make_rgb_device< rs5x5_trio_device >( dev_info );

            if( pid == ds::D585_2C_PROTO_PID
                && ds::is_d585_rgb_concurrency_topology( _group.uvc_devices ) )
                return make_rgb_device< rs5x5_rgb_concurrency_device >( dev_info );

            if( ds::is_dual_rgb_pid( pid ) )
                return make_rgb_device< rs5x5_device >( dev_info );

            switch( pid )
            {
            case ds::D555_PID:
                return std::make_shared< rs555_device >( dev_info );
            case ds::D585_LEGACY_PID:
                return std::make_shared< rs585_legacy_device >( dev_info );
            case ds::D585S_PID:
                return std::make_shared< rs585s_device >( dev_info );
            case ds::D535_3C_PID:
            case ds::D535F_PID:
            case ds::D585_3C_PID:
            case ds::D585F_PID:
                return make_rgb_device< rs5x5_dedicated_color_device >( dev_info );
            case ds::D585_3C_PROTO_PID:
                return make_rgb_device< rs5x5_dedicated_color_device >( dev_info );
            default:
                throw std::runtime_error( rsutils::string::from() << "unsupported D500 PID 0x" << hexdump( pid ) );
            }
        }
        catch( const std::exception & e )
        {
            // Create a device with partial capabilities instead of failing,
            // but only if the caller opted in via `partial-device-allowed`.
            if( ! ds::is_partial_device_allowed( get_context() ) )
            {
                LOG_ERROR( rsutils::string::from() << "Failed to create device for PID 0x" << std::hex << std::setw( 4 )
                                                   << std::setfill( '0' ) << (int)pid << "! (" << e.what() << ")" );
                throw;
            }
            LOG_WARNING( "PID 0x" << std::hex << std::setw( 4 ) << std::setfill( '0' ) << (int)pid
                                  << " - falling back to partial device (partial-device-allowed=true): " << e.what() );
            return std::make_shared< rs500_device >( dev_info );
        }
    }

    std::vector< std::shared_ptr< d500_info > > d500_info::pick_d500_devices( std::shared_ptr< context > ctx,
                                                                              platform::backend_device_group & group )
    {
        std::vector< platform::uvc_device_info > chosen;
        std::vector< std::shared_ptr< d500_info > > results;

        auto valid_pid = filter_by_product( group.uvc_devices, ds::rs500_sku_pid );
        auto group_devices = group_devices_and_hids_by_unique_id( group_devices_by_unique_id( valid_pid ), group.hid_devices );

        for( auto & g : group_devices )
        {
            auto & devices = g.first;
            auto & hids = g.second;

            bool is_mi_0_present = mi_present( devices, 0 );

            if( ! devices.empty() && is_mi_0_present )
            {
                platform::usb_device_info hwm;

                std::vector< platform::usb_device_info > hwm_devices;
                if( ds::d500_try_fetch_usb_device( group.usb_devices, devices.front(), hwm ) )
                {
                    hwm_devices.push_back( hwm );
                }

                chosen.insert( chosen.end(), devices.begin(), devices.end() );
                auto info = std::make_shared< d500_info >( ctx,
                                                           std::move( devices ),
                                                           std::move( hwm_devices ),
                                                           std::move( hids ) );
                results.push_back( info );
            }
        }

        trim_device_list( group.uvc_devices, chosen );

        return results;
    }
}
