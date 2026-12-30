// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "v4l-mipi-logic.h"
#include "v4l-ioctl.h"  // xioctl()

#include <src/librealsense-exception.h>  // linux_backend_exception

#include <src/platform/uvc-device.h>  // extension_unit
#include <src/platform/hid-data.h>    // hid_mipi_data_32
#include <src/intent/contract/rs_intent_tlv.h>
#include <rsutils/string/from.h>

#include <linux/media.h>  // media_device_info, MEDIA_IOC_DEVICE_INFO

#include <fcntl.h>      // open(), O_RDWR
#include <sys/ioctl.h>  // ioctl()
#include <unistd.h>     // close()

#include <algorithm>
#include <cstring>
#include <regex>
#include <thread>
#include <chrono>
#include <memory>
#include <functional>

namespace librealsense
{
    namespace platform
    {
        namespace v4l_mipi_logic
        {
            // MIPI/GMSL V4L2 control ids. Mirrors the driver's RS_CAMERA_CID_BASE range.
            static constexpr uint32_t RS_STREAM_CONFIG_0                    = 0x4000;
            static constexpr uint32_t RS_CAMERA_CID_BASE                    = ( V4L2_CTRL_CLASS_CAMERA | RS_STREAM_CONFIG_0 );
            static constexpr uint32_t RS_CAMERA_CID_LASER_POWER             = ( RS_CAMERA_CID_BASE + 0x01 );
            static constexpr uint32_t RS_CAMERA_CID_MANUAL_LASER_POWER      = ( RS_CAMERA_CID_BASE + 0x02 );
            static constexpr uint32_t RS_CAMERA_DEPTH_CALIBRATION_TABLE_GET = ( RS_CAMERA_CID_BASE + 0x03 );
            static constexpr uint32_t RS_CAMERA_DEPTH_CALIBRATION_TABLE_SET = ( RS_CAMERA_CID_BASE + 0x04 );
            static constexpr uint32_t RS_CAMERA_COEFF_CALIBRATION_TABLE_GET = ( RS_CAMERA_CID_BASE + 0x05 );
            static constexpr uint32_t RS_CAMERA_COEFF_CALIBRATION_TABLE_SET = ( RS_CAMERA_CID_BASE + 0x06 );
            static constexpr uint32_t RS_CAMERA_CID_FW_VERSION              = ( RS_CAMERA_CID_BASE + 0x07 );
            static constexpr uint32_t RS_CAMERA_CID_GVD                     = ( RS_CAMERA_CID_BASE + 0x08 );
            static constexpr uint32_t RS_CAMERA_CID_AE_ROI_GET              = ( RS_CAMERA_CID_BASE + 0x09 );
            static constexpr uint32_t RS_CAMERA_CID_AE_ROI_SET              = ( RS_CAMERA_CID_BASE + 0x0A );
            static constexpr uint32_t RS_CAMERA_CID_AE_SETPOINT_GET         = ( RS_CAMERA_CID_BASE + 0x0B );
            static constexpr uint32_t RS_CAMERA_CID_AE_SETPOINT_SET         = ( RS_CAMERA_CID_BASE + 0x0C );
            static constexpr uint32_t RS_CAMERA_CID_ERB                     = ( RS_CAMERA_CID_BASE + 0x0D );
            static constexpr uint32_t RS_CAMERA_CID_EWB                     = ( RS_CAMERA_CID_BASE + 0x0E );
            static constexpr uint32_t RS_CAMERA_CID_HWMC_LEGACY             = ( RS_CAMERA_CID_BASE + 0x0F );
            static constexpr uint32_t RS_CAMERA_CID_SYNC_MODE               = ( RS_CAMERA_CID_BASE + 0x10 );
            static constexpr uint32_t RS_CAMERA_CID_MANUAL_EXPOSURE         = ( RS_CAMERA_CID_BASE + 0x11 );
            static constexpr uint32_t RS_CAMERA_CID_LASER_POWER_LEVEL       = ( RS_CAMERA_CID_BASE + 0x12 );
            static constexpr uint32_t RS_CAMERA_CID_EXPOSURE_MODE           = ( RS_CAMERA_CID_BASE + 0x13 );
            static constexpr uint32_t RS_CAMERA_CID_WHITE_BALANCE_MODE      = ( RS_CAMERA_CID_BASE + 0x14 );
            static constexpr uint32_t RS_CAMERA_CID_PRESET                  = ( RS_CAMERA_CID_BASE + 0x15 );
            static constexpr uint32_t RS_CAMERA_CID_EMITTER_FREQUENCY       = ( RS_CAMERA_CID_BASE + 0x16 ); // MIPI projector frequency: 0->57[KHz], 1->91[KHz]
            static constexpr uint32_t RS_CAMERA_CID_SOC_PVT_TEMPERATURE     = ( RS_CAMERA_CID_BASE + 0x18 );
            static constexpr uint32_t RS_CAMERA_CID_PROJECTOR_TEMPERATURE   = ( RS_CAMERA_CID_BASE + 0x19 );
            static constexpr uint32_t RS_CAMERA_CID_OHM_TEMPERATURE         = ( RS_CAMERA_CID_BASE + 0x1A );
            static constexpr uint32_t RS_CAMERA_CID_ERROR_CODE              = ( RS_CAMERA_CID_BASE + 0x1B );
            static constexpr uint32_t RS_CAMERA_CID_HWMC                    = ( RS_CAMERA_CID_BASE + 0x20 );
            static constexpr uint32_t RS_CAMERA_CID_READOUT_SHAPING         = ( RS_CAMERA_CID_BASE + 0x22 );
            static constexpr uint32_t RS_CAMERA_CID_AE_MODE                 = ( RS_CAMERA_CID_BASE + 0x23 );
            static constexpr uint32_t RS_CAMERA_CID_DEVICE_MODE             = ( RS_CAMERA_CID_BASE + 0x24 ); // Dual RGB (2C) vs dedicated color sensor (3C)
            static constexpr uint32_t RS_CAMERA_CID_2C_AE_POLICY            = ( RS_CAMERA_CID_BASE + 0x25 );
            static constexpr uint32_t RS_CAMERA_CID_GYRO_SENSITIVITY        = ( RS_CAMERA_CID_BASE + 0x26 );
            static constexpr uint32_t RS_CAMERA_CID_ACCEL_SENSITIVITY       = ( RS_CAMERA_CID_BASE + 0x27 );
            static constexpr uint32_t RS_CAMERA_CID_OD_DISTANCE             = ( RS_CAMERA_CID_BASE + 0x28 );
            // D500 DPP composite XU CIDs, matching the MIPI driver's D500_CAMERA_CID_*
            // allocations (see realsense_mipi_platform_driver#658).
            static constexpr uint32_t RS_CAMERA_CID_MINZ                    = ( RS_CAMERA_CID_BASE + 44 );
            static constexpr uint32_t RS_CAMERA_CID_DECIMATION_FILTER_DPP   = ( RS_CAMERA_CID_BASE + 49 );
            static constexpr uint32_t RS_CAMERA_CID_TEMPORAL_FILTER_DPP     = ( RS_CAMERA_CID_BASE + 51 );

            static constexpr uint32_t RS_CAMERA_CID_ALIGNED_DEPTH           = ( RS_CAMERA_CID_BASE + 55 );
            static constexpr uint32_t RS_CAMERA_CID_DEPTH_MAPPING_PARAMS    = ( RS_CAMERA_CID_BASE + 79 );
            static constexpr uint32_t RS_CAMERA_CID_DUAL_RGB_RECTIFICATION  = ( RS_CAMERA_CID_BASE + 81 );
            static constexpr uint32_t RS_CAMERA_CID_PASSIVE_DEPTH           = ( RS_CAMERA_CID_BASE + 17 ); // D500 reuses D400's manual-exposure offset
            static constexpr uint32_t RS_CAMERA_CID_HEALTH_FIRST_D400       = ( RS_CAMERA_CID_BASE + 56 );
            static constexpr uint32_t RS_CAMERA_CID_HEALTH_FIRST_D500       = ( RS_CAMERA_CID_BASE + 67 );
            static constexpr uint32_t RS_CAMERA_CID_BOOT_PRIORITY           = ( RS_CAMERA_CID_BASE + 76 );
            static constexpr uint32_t RS_CAMERA_CID_INTENT                  = ( RS_CAMERA_CID_BASE + RS_INTENT_GMSL_INTENT_CID_OFFSET );
            static constexpr uint32_t RS_CAMERA_CID_INTENT_STATUS           = ( RS_CAMERA_CID_BASE + RS_INTENT_GMSL_STATUS_CID_OFFSET );
            static constexpr uint32_t RS_CAMERA_CID_OCCG_SEGMENTATION       = ( RS_CAMERA_CID_BASE + 58 );
            static constexpr uint32_t RS_CAMERA_CID_LPCL_SEGMENTATION       = ( RS_CAMERA_CID_BASE + 59 );
            static constexpr uint32_t RS_CAMERA_CID_PCL_OCCLUSION_REMOVAL   = ( RS_CAMERA_CID_BASE + 60 );
            static constexpr uint32_t RS_CAMERA_CID_PCL_SEGMENTATION        = ( RS_CAMERA_CID_BASE + 80 );

            static constexpr uint8_t GVD_VALID_OPCODE = 0x10;

            // MIPI depth XU unit (subdevice 0), matching ds::depth_xu.
            static constexpr uint8_t RS_DEPTH_XU_UNIT = 0x03;

            // MIPI depth-XU selector identifiers (subdevice 0).
            static constexpr uint8_t RS_HWMONITOR                       = 0x01;
            static constexpr uint8_t RS_DEPTH_EMITTER_ENABLED           = 0x02;
            static constexpr uint8_t RS_EXPOSURE                        = 0x03;
            static constexpr uint8_t RS_LASER_POWER                     = 0x04;
            static constexpr uint8_t RS_HARDWARE_PRESET                 = 0x06;
            static constexpr uint8_t RS_ERROR_REPORTING                 = 0x07;
            static constexpr uint8_t RS_EXT_TRIGGER                     = 0x08;
            static constexpr uint8_t RS_ASIC_AND_PROJECTOR_TEMPERATURES = 0x09;
            static constexpr uint8_t RS_ENABLE_AUTO_WHITE_BALANCE       = 0x0A;
            static constexpr uint8_t RS_ENABLE_AUTO_EXPOSURE            = 0x0B;
            static constexpr uint8_t RS_LED_PWR                         = 0x0E;
            static constexpr uint8_t RS_EMITTER_FREQUENCY               = 0x10; // Match to DS5_EMITTER_FREQUENCY
            static constexpr uint8_t RS_DEPTH_AUTO_EXPOSURE_MODE        = 0x11;
            static constexpr uint8_t RS_EXTERNAL_SYNC                   = 0x12;
            static constexpr uint8_t RS_READOUT_SHAPING                 = 0x13;
            static constexpr uint8_t RS_PVT_TEMPERATURE                 = 0x15;
            static constexpr uint8_t RS_PROJECTOR_TEMPERATURE           = 0x16;
            static constexpr uint8_t RS_OHM_TEMPERATURE                 = 0x17;
            static constexpr uint8_t RS_COLORED_IR_AE_POLICY            = 0x19; // d500_xu_id::COLORED_IR_AE_POLICY
            static constexpr uint8_t RS_EXTERNAL_SYNC_D500              = 0x1A; // d500_xu_id::EXTERNAL_SYNC_MODE
            static constexpr uint8_t RS_PASSIVE_DEPTH                   = 0x1B; // d500_xu_id::PASSIVE_DEPTH
            static constexpr uint8_t RS_BOOT_PRIORITY                   = 0x1F; // d500_xu_id::BOOT_PRIORITY

            // D500-only selectors that collide with a different D400 control at the same number.
            static constexpr uint8_t RS_DUAL_RGB_RECTIFICATION = 0x0E; // vs RS_LED_PWR
            static constexpr uint8_t RS_ALIGN_DEPTH           = 0x10; // vs RS_EMITTER_FREQUENCY
            static constexpr uint8_t RS_DECIMATION_FILTER_DPP = 0x11; // vs RS_DEPTH_AUTO_EXPOSURE_MODE
            static constexpr uint8_t RS_DUAL_RGB_MODE         = 0x12; // vs RS_EXTERNAL_SYNC
            static constexpr uint8_t RS_TEMPORAL_FILTER_DPP   = 0x13; // vs RS_READOUT_SHAPING
            static constexpr uint8_t RS_ICR_CONTROL          = 0x14; // D500 only, no D400 counterpart

            // D500 inference XU, on subdevice 0 like the depth XU but with its own unit and selectors.
            static constexpr uint8_t RS_INFERENCE_XU_UNIT     = 0x10;
            static constexpr uint8_t RS_DETECTION_DISTANCE    = 0x01;

            // D500 Mapping XU (ds::mapping_xu); over MIPI its controls are on the Depth node
            static constexpr uint8_t RS_MAPPING_XU_UNIT       = 0x18;
            static constexpr uint8_t RS_OCCG_SEGMENTATION     = 0x05;
            static constexpr uint8_t RS_LPCL_SEGMENTATION     = 0x06;
            static constexpr uint8_t RS_PCL_OCCLUSION_REMOVAL = 0x07;
            static constexpr uint8_t RS_MAPPING_PARAMS        = 0x0A;
            static constexpr uint8_t RS_PCL_SEGMENTATION      = 0x0C;

            // Health controls of the IMU node (health::GMSL_HEALTH_XU): selectors 1 to 9, in the order of the CIDs
            static constexpr uint8_t RS_HEALTH_XU_UNIT        = 0xF0;
            static constexpr uint8_t RS_HEALTH_CONTROLS_COUNT = 9;

            bool is_auto_exposure_control( uint8_t control )
            {
                return control == RS_ENABLE_AUTO_EXPOSURE;
            }

            std::vector< uint8_t > get_gvd( const std::string & dev_name )
            {
                // RAII to close the fd on every exit path
                std::unique_ptr< int, std::function< void( int * ) > > fd( new int( open( dev_name.c_str(), O_RDWR ) ),
                                                                           []( int * d ) { if( d && *d >= 0 ) ::close( *d ); delete d; } );
                if( *fd < 0 )
                    throw linux_backend_exception( "Mipi device GVD could not be read" );

                // GVD payload has different size depending on product line. Query the control's size so the full struct is read.
                struct v4l2_query_ext_ctrl qctrl = {};
                qctrl.id = RS_CAMERA_CID_GVD;
                if( xioctl( *fd, VIDIOC_QUERY_EXT_CTRL, &qctrl ) != 0 || qctrl.elems == 0 )
                    throw linux_backend_exception( "Mipi device GVD size could not be queried" );

                std::vector< uint8_t > gvd( qctrl.elems * qctrl.elem_size, 0 );
                struct v4l2_ext_control ctrl;

                ctrl.id = RS_CAMERA_CID_GVD;
                ctrl.size = gvd.size();
                ctrl.p_u8 = gvd.data();

                struct v4l2_ext_controls ext;

                ext.ctrl_class = V4L2_CTRL_CLASS_CAMERA;
                ext.controls = &ctrl;
                ext.count = 1;

                const int MAX_EINVAL_ATTEMPTS = 2;
                int retries = 5;
                int attempts = 0;
                bool opcode_ok = false;
                bool answered = false;
                int last_errno = 0;
                while( ! opcode_ok && retries-- )
                {
                    ++attempts;
                    if( xioctl( *fd, VIDIOC_G_EXT_CTRLS, &ext ) == 0 )
                    {
                        answered = true;
                        auto opcode = gvd[0];
                        if( opcode != GVD_VALID_OPCODE )
                            LOG_WARNING( "Wrong opcode when pulling GVD: gvd[0] returned as: " << static_cast< int >( opcode ) );
                        else
                            opcode_ok = true;
                    }
                    else
                    {
                        last_errno = errno;
                        // a stale node fails with EINVAL and does not recover, no point in more retries
                        if( last_errno == EINVAL && attempts >= MAX_EINVAL_ATTEMPTS )
                            break;
                    }
                    if( ! opcode_ok && retries )  // wait before the next attempt, but not after the last
                        std::this_thread::sleep_for( std::chrono::milliseconds( 100 ) );
                }

                if( ! opcode_ok )
                {
                    if( ! answered && last_errno == EINVAL )  // stale node, no live device behind it (e.g. GMSL link lost)
                    {
                        LOG_WARNING( "No GVD from " << dev_name << ": " << strerror( last_errno ) );
                        return {};
                    }
                    throw linux_backend_exception( "Failed to pull a valid GVD from " + dev_name );
                }

                return gvd;
            }

            bool is_format_supported_on_node( const std::string & dev_name, std::string v4l_4cc_fmt )
            {
                int fd = open( dev_name.c_str(), O_RDWR );
                if( fd < 0 )
                    throw linux_backend_exception( "Mipi device format could not be grabbed" );

                struct v4l2_fmtdesc fmtdesc;
                memset( &fmtdesc, 0, sizeof( fmtdesc ) );
                fmtdesc.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

                uint32_t format;
                memcpy( &format, v4l_4cc_fmt.c_str(), sizeof( format ) );

                while( ioctl( fd, VIDIOC_ENUM_FMT, &fmtdesc ) == 0 )
                {
                    if( fmtdesc.pixelformat == format )
                    {
                        ::close( fd );
                        return true;
                    }

                    fmtdesc.index++;
                }

                ::close( fd );

                return false;
            }

            bool is_device_depth_node( const std::string & dev_name )
            {
                bool is_depth = false;

                // first search video node links, for example, video-rs-depth-0
                std::smatch match;
                static std::regex video_dev_rs( "video-rs-" );
                static std::regex video_dev_depth( "video-rs-depth-\\d+$" );
                if( std::regex_search( dev_name, match, video_dev_rs ) )
                {
                    if( std::regex_search( dev_name, match, video_dev_depth ) )
                        is_depth = true;
                    else
                        is_depth = false;
                }
                // then search video nodes to find the depth node
                else if( is_format_supported_on_node( dev_name, "Z16 " ) )
                    is_depth = true;
                else
                    is_depth = false;

                return is_depth;
            }

            void get_device_info( const std::string & dev_name, std::string & bus_info, std::string & card )
            {
                struct v4l2_capability vcap;
                int fd = open( dev_name.c_str(), O_RDWR );
                if( fd < 0 )
                    throw linux_backend_exception( "Mipi device capability could not be grabbed" );
                int err = ioctl( fd, VIDIOC_QUERYCAP, &vcap );
                if( err )
                {
                    struct media_device_info mdi;

                    err = ioctl( fd, MEDIA_IOC_DEVICE_INFO, &mdi );
                    if( ! err )
                    {
                        if( mdi.bus_info[0] )
                            bus_info = mdi.bus_info;
                        else
                            bus_info = std::string( "platform:" ) + mdi.driver;

                        if( mdi.model[0] )
                            card = mdi.model;
                        else
                            card = mdi.driver;
                    }
                }
                else
                {
                    bus_info = reinterpret_cast< const char * >( vcap.bus_info );
                    card = reinterpret_cast< const char * >( vcap.card );
                }

                ::close( fd );
            }

            int parse_video_index( const std::string & name )
            {
                static std::regex video_dev_index( "\\d+$" );
                std::smatch match;
                if( ! std::regex_search( name, match, video_dev_index ) )
                {
                    LOG_WARNING( "Unresolved Video4Linux device pattern: " << name << ", device is skipped" );
                    throw linux_backend_exception( "Unresolved Video4Linux device, device is skipped" );
                }
                return std::stoi( match[0] );
            }

            void derive_mi_and_cam_id( int video_index, uint16_t & mi, int & cam_id )
            {
                //  D457 exposes (assuming first_video_index = 0):
                // - video0 for Depth and video1 for Depth's md.
                // - video2 for RGB and video3 for RGB's md.
                // - video4 for IR and video5 for IR's md.
                // - video6 for IMU (accel or gyro TBD)
                // next several lines permit to use D457 even if a usb device has already "taken" the video0,1,2 (for example)
                // further development is needed to permit use of several mipi devices
                static int first_video_index = video_index;

                // Use camera_video_nodes as number of /dev/video[%d] for each camera sensor subset
                const int camera_video_nodes = 7;
                cam_id = video_index / camera_video_nodes;
                int ind = ( video_index - first_video_index )
                    % camera_video_nodes;  // offset from first mipi video node and assume 6 nodes per mipi camera
                if( ind == 0 || ind == 2 || ind == 4 )
                    mi = 0;  // video node indicator
                else if( ind == 1 || ind == 3 || ind == 5 )
                    mi = 3;  // metadata node indicator
                else if( ind == 6 )
                    mi = 4;  // IMU node indicator
                else
                {
                    LOG_WARNING( "Unresolved Video4Linux device mi, device is skipped" );
                    throw linux_backend_exception( "Unresolved Video4Linux device, device is skipped" );
                }
            }

            std::string rs_enum_video_node_name( const std::string & sensor, int cam_idx, bool metadata )
            {
                return "video-rs-" + sensor + ( metadata ? "-md-" : "-" ) + std::to_string( cam_idx );
            }

            std::string rs_enum_dfu_node_path( int cam_idx )
            {
                return "/dev/d4xx-dfu-" + std::to_string( cam_idx );
            }

            uint32_t option_to_cid( rs2_option option )
            {
                switch( option )
                {
                case RS2_OPTION_BACKLIGHT_COMPENSATION: return V4L2_CID_BACKLIGHT_COMPENSATION;
                case RS2_OPTION_BRIGHTNESS: return V4L2_CID_BRIGHTNESS;
                case RS2_OPTION_CONTRAST: return V4L2_CID_CONTRAST;
                case RS2_OPTION_EXPOSURE: return V4L2_CID_EXPOSURE_ABSOLUTE;
                case RS2_OPTION_GAIN: return V4L2_CTRL_CLASS_IMAGE_SOURCE | 0x903;
                case RS2_OPTION_GAMMA: return V4L2_CID_GAMMA;
                case RS2_OPTION_HUE: return V4L2_CID_HUE;
                case RS2_OPTION_LASER_POWER: return V4L2_CID_EXPOSURE_ABSOLUTE;
                case RS2_OPTION_EMITTER_ENABLED: return V4L2_CID_EXPOSURE_AUTO;
                case RS2_OPTION_SATURATION: return V4L2_CID_SATURATION;
                case RS2_OPTION_SHARPNESS: return V4L2_CID_SHARPNESS;
                case RS2_OPTION_WHITE_BALANCE: return V4L2_CID_WHITE_BALANCE_TEMPERATURE;
                case RS2_OPTION_ENABLE_AUTO_EXPOSURE: return V4L2_CID_EXPOSURE_AUTO; // Automatic gain/exposure control
                case RS2_OPTION_ENABLE_AUTO_WHITE_BALANCE: return V4L2_CID_AUTO_WHITE_BALANCE;
                case RS2_OPTION_POWER_LINE_FREQUENCY : return V4L2_CID_POWER_LINE_FREQUENCY;
                case RS2_OPTION_AUTO_EXPOSURE_PRIORITY: return V4L2_CID_EXPOSURE_AUTO_PRIORITY;
                case RS2_OPTION_GYRO_SENSITIVITY: return RS_CAMERA_CID_GYRO_SENSITIVITY;
                case RS2_OPTION_ACCEL_SENSITIVITY: return RS_CAMERA_CID_ACCEL_SENSITIVITY;
                default: throw linux_backend_exception( rsutils::string::from() << "no v4l2 mipi mapping cid for option " << option );
                }
            }

            // MIPI controls map - temporal solution to bypass backend interface with actual codes.
            // The two families reuse selector numbers for different controls, so the ones they
            // disagree on are split on `is_d5xx` - see the D500 block below.
            static uint32_t depth_xu_to_cid( uint8_t control, bool is_d5xx )
            {
                if( is_d5xx )
                {
                    switch( control )
                    {
                    case RS_DUAL_RGB_MODE: return RS_CAMERA_CID_DEVICE_MODE;
                    case RS_COLORED_IR_AE_POLICY: return RS_CAMERA_CID_2C_AE_POLICY;
                    // D500 composite DPP controls - LibRS-side ctrl ids from ds-private.h that
                    // route to the driver's D500_CAMERA_CID_MINZ / _DECIMATION_FILTER_DPP /
                    // _TEMPORAL_FILTER_DPP composite CIDs. MINZ is what LibRS calls ICR.
                    case RS_DECIMATION_FILTER_DPP: return RS_CAMERA_CID_DECIMATION_FILTER_DPP;
                    case RS_TEMPORAL_FILTER_DPP:   return RS_CAMERA_CID_TEMPORAL_FILTER_DPP;
                    case RS_ICR_CONTROL:          return RS_CAMERA_CID_MINZ;
                    case RS_ALIGN_DEPTH:           return RS_CAMERA_CID_ALIGNED_DEPTH;
                    case RS_PASSIVE_DEPTH:         return RS_CAMERA_CID_PASSIVE_DEPTH;
                    case RS_BOOT_PRIORITY:          return RS_CAMERA_CID_BOOT_PRIORITY;
                    case RS_DUAL_RGB_RECTIFICATION: return RS_CAMERA_CID_DUAL_RGB_RECTIFICATION;
                    case RS_INTENT_XU_INTENT:       return RS_CAMERA_CID_INTENT;
                    case RS_INTENT_XU_STATUS:       return RS_CAMERA_CID_INTENT_STATUS;
                    default: break;  // the rest are common to both families
                    }
                }

                switch( control )
                {
                case RS_HWMONITOR: return RS_CAMERA_CID_HWMC;
                case RS_DEPTH_EMITTER_ENABLED: return RS_CAMERA_CID_LASER_POWER;
                case RS_EXPOSURE: return V4L2_CID_EXPOSURE_ABSOLUTE;
                case RS_LASER_POWER: return RS_CAMERA_CID_MANUAL_LASER_POWER;
                case RS_ENABLE_AUTO_WHITE_BALANCE : return RS_CAMERA_CID_WHITE_BALANCE_MODE;
                case RS_ENABLE_AUTO_EXPOSURE: return V4L2_CID_EXPOSURE_AUTO;
                case RS_HARDWARE_PRESET : return RS_CAMERA_CID_PRESET;
                case RS_EMITTER_FREQUENCY : return RS_CAMERA_CID_EMITTER_FREQUENCY;
                case RS_DEPTH_AUTO_EXPOSURE_MODE : return RS_CAMERA_CID_AE_MODE;
                case RS_EXTERNAL_SYNC :
                case RS_EXTERNAL_SYNC_D500 : return RS_CAMERA_CID_SYNC_MODE;
                case RS_READOUT_SHAPING : return RS_CAMERA_CID_READOUT_SHAPING;
                case RS_PVT_TEMPERATURE : return RS_CAMERA_CID_SOC_PVT_TEMPERATURE;
                case RS_OHM_TEMPERATURE : return RS_CAMERA_CID_OHM_TEMPERATURE;
                case RS_PROJECTOR_TEMPERATURE : return RS_CAMERA_CID_PROJECTOR_TEMPERATURE;
                case RS_ERROR_REPORTING : return RS_CAMERA_CID_ERROR_CODE;
                // D457 Missing functionality
                //case RS_EXT_TRIGGER: TBD;
                //case RS_ASIC_AND_PROJECTOR_TEMPERATURES: TBD;
                //case RS_LED_PWR: TBD;

                default: throw linux_backend_exception( rsutils::string::from() << "no v4l2 mipi cid for XU depth control " << std::dec << int( control ) );
                }
            }

            static uint32_t inference_xu_to_cid( uint8_t control )
            {
                switch( control )
                {
                case RS_DETECTION_DISTANCE: return RS_CAMERA_CID_OD_DISTANCE;
                default: throw linux_backend_exception( rsutils::string::from() << "no v4l2 mipi cid for D500 inference XU control " << std::dec << int( control ) );
                }
            }

            static uint32_t mapping_xu_to_cid( uint8_t control )
            {
                switch( control )
                {
                case RS_OCCG_SEGMENTATION: return RS_CAMERA_CID_OCCG_SEGMENTATION;
                case RS_LPCL_SEGMENTATION: return RS_CAMERA_CID_LPCL_SEGMENTATION;
                case RS_PCL_OCCLUSION_REMOVAL: return RS_CAMERA_CID_PCL_OCCLUSION_REMOVAL;
                case RS_MAPPING_PARAMS: return RS_CAMERA_CID_DEPTH_MAPPING_PARAMS;
                case RS_PCL_SEGMENTATION: return RS_CAMERA_CID_PCL_SEGMENTATION;
                default: throw not_implemented_exception( rsutils::string::from() << "no v4l2 mipi cid for D500 mapping XU control " << std::dec << int( control ) );
                }
            }

            uint32_t xu_to_cid( const extension_unit & xu, uint8_t control, bool is_d5xx )
            {
                if( 0 != xu.subdevice )
                    throw linux_backend_exception( rsutils::string::from() << "MIPI Controls mapping is for Depth XU only, requested for subdevice " << xu.subdevice );

                if( is_d5xx && xu.unit == RS_INFERENCE_XU_UNIT )
                    return inference_xu_to_cid( control );
                if( is_d5xx && xu.unit == RS_MAPPING_XU_UNIT )
                    return mapping_xu_to_cid( control );
                if( xu.unit == RS_HEALTH_XU_UNIT && control >= 1 && control <= RS_HEALTH_CONTROLS_COUNT )
                    return ( is_d5xx ? RS_CAMERA_CID_HEALTH_FIRST_D500 : RS_CAMERA_CID_HEALTH_FIRST_D400 ) + control - 1;
                // Selectors repeat across XUs, so another unit must not be looked up in the depth table
                if( xu.unit != RS_DEPTH_XU_UNIT )
                    throw not_implemented_exception( rsutils::string::from() << "no v4l2 mipi cid for XU unit " << std::dec << int( xu.unit ) << " control " << int( control ) );
                return depth_xu_to_cid( control, is_d5xx );
            }

            std::vector< uint8_t * > get_imu_reports( uint8_t * buffer, size_t buffer_size )
            {
                size_t const report_size = sizeof( hid_mipi_data_32 );
                uint8_t const state_valid = 2;  // typeID 0 means no second report; skip1 is the state

                // Frame too small for two IMU values, assuming only one is present
                if( buffer_size < 2 * report_size )
                    return { buffer };

                auto const * first = reinterpret_cast< const hid_mipi_data_32 * >( buffer );
                auto const * second = first + 1;
                auto is_valid = [&]( const hid_mipi_data_32 * report )
                {
                    return ( report->typeID == hid_mipi_accel || report->typeID == hid_mipi_gyro ) && report->skip1 == state_valid;
                };
                auto is_zero_from = [&]( size_t offset )
                {
                    return std::all_of( buffer + offset, buffer + buffer_size, []( uint8_t b ) { return b == 0; } );
                };

                // Frame big enough for two reports but only one exists, return it
                if( second->typeID == 0 )
                {
                    if( is_valid( first ) && is_zero_from( report_size ) )
                        return { buffer };
                    return {};
                }

                // Expecting two IMU values
                if( ! is_valid( first ) || ! is_valid( second ) || first->typeID == second->typeID || ! is_zero_from( 2 * report_size ) )
                    return {};
                if( second->hwTs < first->hwTs || ( second->hwTs == first->hwTs && second->typeID == hid_mipi_accel ) )
                    return { buffer + report_size, buffer };
                return { buffer, buffer + report_size };
            }
        }  // namespace v4l_mipi_logic
    }  // namespace platform
}  // namespace librealsense
