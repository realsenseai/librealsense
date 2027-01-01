// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2022 RealSense, Inc. All Rights Reserved.

#pragma once

#include "ds/ds-private.h"
#include <src/core/notification.h>
#include <src/intent/contract/rs_intent_tlv.h>
#include <rsutils/type/fourcc.h>

namespace librealsense
{
    namespace platform {
        struct uvc_device_info;
    }

    namespace ds
    {
        // devices under Intel VID
        const uint16_t D555_PID           = 0x0B56;
        const uint16_t D555_RECOVERY_PID  = 0x0ADE;
        const uint16_t D585S_RECOVERY_PID = 0x0ADD;
        const uint16_t D585_LEGACY_PID    = 0x0B6A; // D585S without the safety. Used to demo capabilities to customers.
        const uint16_t D585S_PID          = 0x0B6B; // D585S, S for safety
        // devices under RealSense VID
        const uint16_t D500_RECOVERY_PID      = 0x0CFD; // Shared across the D500 family
        const uint16_t D500_USB2_RECOVERY_PID = 0x0CFE; // Fallback for USB2 hosts
        const uint16_t D500_MIPI_RECOVERY_PID = 0xBBDD; // D500 MIPI/GMSL DFU recovery (synthetic; no USB enumeration)
        const uint16_t D535_2C_PID            = 0x0C01;
        const uint16_t D535_3C_PID            = 0x0C02;
        const uint16_t D535F_PID              = 0x0C03; // 3C with IR only L/R cover
        const uint16_t D585_2C_PID            = 0x0C04;
        const uint16_t D585_3C_PID            = 0x0C05;
        const uint16_t D585F_PID              = 0x0C06; // 3C with IR only L/R cover
        const uint16_t D585_2C_PROTO_PID      = 0x0C07;
        const uint16_t D585_3C_PROTO_PID      = 0x0C08;
        const uint16_t D535_2C_PASSIVE_PID    = 0x0C0A; // 2C without a projector

        enum d500_xu_id : uint8_t // Note: some values may differ from the D400-family depth_xu selectors in ds-private.h.
        {
            DETECTION_DISTANCE    = 0x01,  // Enable FW depth-derived distance for detections
            DUAL_RGB_RECTIFICATION = 0x0E, // Reuses the LED power slot
            ALIGN_DEPTH           = 0x10,  // Enable depth-to-RGB alignment for OD distance; must be sent before depth streaming starts
            DUAL_RGB_MODE         = 0x12,  // FW spec: csEU_CONTROL_ADVANCED_DEVICE_MODE. 1-byte GET/SET: 0 = dedicated color sensor (3C), 1 = dual RGB (2C). SET triggers PID change on next enumeration.
            PVT_TEMPERATURE       = 0x15,
            PROJECTOR_TEMPERATURE = 0x16,
            OHM_TEMPERATURE       = 0x17,
            COLORED_IR_AE_POLICY  = 0x19,
            EXTERNAL_SYNC_MODE    = 0x1A,
            PASSIVE_DEPTH         = 0x1B,  // Dual RGB Passive Depth Mode
            BOOT_PRIORITY         = 0x1F
        };

        // Same GUID as safety_xu. FW publishes as either safety or inference, not both.
        const platform::extension_unit inference_xu = { 0, 0x10, 2,
        { 0xf6c3c3d1, 0x5cde, 0x4477, { 0xad, 0xf0, 0x41, 0x33, 0xf5, 0x8d, 0xa6, 0xf4 } } };

        // Mapping function XU (vfID_UnitExtPointCloud), in the EP12 Mapping UVC function.
        // GUID: {794C4FF5-7919-4657-81C0-30C0471F62DE}, as in the FW Mapping XU descriptor.
        const platform::extension_unit mapping_xu = { 0, 0x18, 2,
        { 0x794c4ff5, 0x7919, 0x4657, { 0x81, 0xc0, 0x30, 0xc0, 0x47, 0x1f, 0x62, 0xde } } };

        enum d500_mapping_xu_id : uint8_t
        {
            STREAM_SELECT               = 0x01,  // Phase 2: 0 auto, 1 PCL, 2 LPCL, 3 OG, 4 segmentation mask (SDK-internal)
            SEGMENTATION_CLASS          = 0x03,  // bitmask of segmentation classes
            PCL_FORMAT                  = 0x04,  // Phase 2: 0 = XYZ, 1 = XYZRGB (SDK-internal)
            OCCUPANCY_GRID_SEGMENTATION = 0x05,  // Occupancy Grid Segmentation: 0 = off, 1 = on
            LPCL_SEGMENTATION           = 0x06,  // LPCL Segmentation (Labeled Point Cloud): 0 = off, 1 = on
            PCL_OCCLUSION_REMOVAL       = 0x07,  // PCL Occlusion Removal (XYZRGB): 0 = off, 1 = on
            GET_PROFILES                = 0x08,  // read-only: the profiles the camera runs
            DEPTH_MAPPING_PARAMS        = 0x0A,  // OG/LPCL params as JSON (D5x5 family only)
            PCL_SEGMENTATION            = 0x0C   // PCL Segmentation: 0 = off, 1 = on
        };
        // Several streams share a UVC tuple (GREY 640x360 is LPCL, XYZ PCL or the segmentation mask); this selects one before the commit
        enum d500_mapping_stream_select : uint8_t
        {
            MAPPING_STREAM_PCL = 1,
            MAPPING_STREAM_LPCL = 2,
            MAPPING_STREAM_OG = 3,
            MAPPING_STREAM_SEGMENTATION = 4
        };
        const int DEPTH_MAPPING_PARAMS_LEN = 1024;  // fixed control length; caps the JSON
        const uint16_t DEPTH_MAPPING_PARAMS_VERSION = 1;

#pragma pack(push, 1)
        // Precedes the JSON in both directions, so each side can verify the JSON arrived intact
        struct depth_mapping_params_header
        {
            uint16_t version;
            uint16_t json_size;  // JSON bytes that follow, no NUL
            uint32_t json_crc;   // CRC-32 of those bytes
        };
#pragma pack(pop)


        // d500 Devices supported by the current version
        static const std::set<std::uint16_t> rs500_sku_pid = {
            D555_PID,
            D585_LEGACY_PID,
            D585S_PID,
            D535_2C_PID,
            D535_2C_PASSIVE_PID,
            D535_3C_PID,
            D535F_PID,
            D585_2C_PID,
            D585_3C_PID,
            D585F_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // d500 PIDs that expose the projector temperature via HKR selector 0x16
        static const std::set<std::uint16_t> d500_projector_temperature_pids = {
            D585S_PID,
            D535_2C_PID,
            D535_3C_PID,
            D535F_PID,
            D585_2C_PID,
            D585_3C_PID,
            D585F_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // D5x5 (non-safety, non-legacy) SKU family: D535 and D585 in their 2C/3C/F/proto variants.
        // D585S has no dual-RGB variant, so it stays out of this set — see uses_interactive_triggered_calibration below.
        static const std::set<std::uint16_t> d5x5_family_pids = {
            D535_2C_PID,
            D535_2C_PASSIVE_PID,
            D535_3C_PID,
            D535F_PID,
            D585_2C_PID,
            D585_3C_PID,
            D585F_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // The products the FW implements the NN upload for; others sharing the FW (D535 in the same device classes) never report it.
        // D555 over Ethernet is a DDS device, not one of these, and has no NN upload.
        static const std::set<std::uint16_t> nn_upload_pids = {
            D555_PID,
            D585_2C_PID,
            D585_3C_PID,
            D585F_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // The products offered the Custom NN stream: the D585 only, though the D555 also takes NN uploads
        static const std::set<std::uint16_t> custom_nn_pids = {
            D585_2C_PID,
            D585_3C_PID,
            D585F_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // SKUs allowed to toggle Dual-RGB (2C) vs Dedicated-Color (3C) via the DUAL_RGB_MODE XU (0x12).
        // The F SKUs are left out: their L/R imagers have IR-only covers.
        static const std::set<std::uint16_t> d5x5_dual_rgb_mode_pids = {
            D535_2C_PID,
            D535_3C_PID,
            D585_2C_PID,
            D585_3C_PID,
            D585_2C_PROTO_PID,
            D585_3C_PROTO_PID
        };

        // Interactive Triggered Calibration eligibility: D5x5 family + D585S safety.
        // D555 stays on the D400 OCC path; D585_LEGACY_PID stays on the current D500 triggered-calibration flow.
        inline bool uses_interactive_triggered_calibration( uint16_t pid )
        {
            return d5x5_family_pids.count( pid ) || pid == D585S_PID;
        }

        // Dual RGB (2C) variants of the D5x5 family: two RGB streams on the depth sensor, no dedicated color sensor
        inline bool is_dual_rgb_pid( uint16_t pid )
        {
            return pid == D535_2C_PID || pid == D535_2C_PASSIVE_PID || pid == D585_2C_PID || pid == D585_2C_PROTO_PID;
        }

        // The devices whose FW can run the pose tracker: the D5x5 with a dedicated color sensor (3C). Dual RGB has no
        // tracker mode yet, but its FW serves the pose HID collection and accepts the pose report; take dual RGB out of
        // this check once only a FW that serves the collection where tracker mode works is supported.
        inline bool is_tracker_pid( uint16_t pid )
        {
            return d5x5_family_pids.count( pid ) && ! is_dual_rgb_pid( pid );
        }

        static const std::map< std::uint16_t, std::string > rs500_sku_names = {
            { D555_PID,               "RealSense D555" },
            { D555_RECOVERY_PID,      "RealSense D555 Recovery" },
            { D585_LEGACY_PID,        "RealSense D585" },
            { D585S_PID,              "RealSense D585S" },
            { D585S_RECOVERY_PID,     "RealSense D585S Recovery"},
            { D500_RECOVERY_PID,      "RealSense D500 Recovery"},
            { D500_USB2_RECOVERY_PID, "RealSense D500 Recovery"},
            { D500_MIPI_RECOVERY_PID, "RealSense D5xx MIPI Recovery"},
            { D535_2C_PID,            "RealSense D535 Dual RGB" },
            { D535_2C_PASSIVE_PID,    "RealSense D535 Passive Dual RGB" },
            { D535_3C_PID,            "RealSense D535" },
            { D535F_PID,              "RealSense D535F" },
            { D585_2C_PID,            "RealSense D585 Dual RGB" },
            { D585_3C_PID,            "RealSense D585" },
            { D585F_PID,              "RealSense D585F" },
            { D585_2C_PROTO_PID,      "RealSense D585 Proto Dual RGB" },
            { D585_3C_PROTO_PID,      "RealSense D585 Prototype" }
        };

        // D500-only HWM opcodes. Shared opcodes are in ds::fw_cmd (ds/ds-private.h).
        enum d500_fw_cmd : uint8_t
        {
            HKR_THERMAL_COMPENSATION = 0x84, // Control HKR thermal compensation
            SAFETY_PRESET_READ       = 0x94, // Read safety preset from given index
            SAFETY_PRESET_WRITE      = 0x95, // Write safety preset to given index
            APM_STROBE_SET           = 0x96, // Control if Laser on constantly or pulse
            APM_STROBE_GET           = 0x99, // Query if Laser on constantly or pulse
            SET_HKR_CONFIG_TABLE     = 0xA6, // HKR Set Internal sub calibration table
            GET_HKR_CONFIG_TABLE     = 0xA7, // HKR Get Internal sub calibration table
            CALIBRESTOREEPROM        = 0xA8, // HKR Store EEPROM Calibration
            RGB_TNR                  = 0xAA, // RGB Temporal Noise Reduction
            TRACKER_OVERLAY          = 0xAB, // Pose tracker features drawn on the color frames; provisional in the FW design
            GET_FW_LOGS              = 0xB4, // Get FW logs extended format
            SET_CALIB_MODE           = 0xB8, // Set Calibration Mode
            GET_CALIB_STATUS         = 0xB9, // Get Calibration Status
            MUX_CONTROL              = 0xC0, // GMSL MUX: have the camera produce or stop a stream multiplexed on the IR node
        };

        // MUX_CONTROL params { version, action, stream id, enable }, ENABLE_WITH_PROFILE adding the profile as data
        const uint32_t MUX_CONTROL_VERSION = 1;
        const uint32_t MUX_OBJECT_DETECTION_STREAM = RS_INTENT_GMSL_MEMBER_OD;  // the ids od_muxed_stream and occupancy_muxed_stream carry
        const uint32_t MUX_OCCUPANCY_STREAM = RS_INTENT_GMSL_MEMBER_OCCUPANCY;
        const uint32_t MUX_LPCL_STREAM = RS_INTENT_GMSL_MEMBER_LPCL;
        const uint32_t MUX_POINT_CLOUD_STREAM = RS_INTENT_GMSL_MEMBER_PCL;  // starts only with its profile; a plain enable picks the camera's default
        const uint32_t MUX_DEPTH_STREAM = 10;  // Depth and Color run on the camera as dependencies of the streams above
        const uint32_t MUX_COLOR_STREAM = 11;
        const uint32_t MUX_POSE_STREAM = 13;  // has no profile and no GET_PROFILES record
        const uint32_t MUX_SEGMENTATION_STREAM = 14;  // not in the Intent contract yet; has no GET_PROFILES record
        // SDK-internal tags of GMSL MUX profiles, never sent to the driver or FW (the FW gets a format byte). They tell XYZRGB from
        // XYZ (GREY), and the segmentation mask from Labeled PCL at 640x360; over USB all arrive as GREY
        const uint32_t MUX_XYZRGB_FOURCC = rsutils::type::fourcc( 'X', 'Y', 'Z', 'C' );
        const uint32_t MUX_SEGMENTATION_FOURCC = rsutils::type::fourcc( 'M', 'A', 'S', 'K' );
        // One entry per camera stream id: the SDK stream and the native format of each of the camera's format codes
        // (PCL: XYZ = 0, XYZRGB = 1, the same in the action 6 profile and the Mapping XU; Depth 10 and Color 11 run for the others)
        const size_t FORMATS_PER_STREAM = 2;
        struct d500_stream { uint32_t id; rs2_stream stream; rs2_format formats[FORMATS_PER_STREAM]; };
        const d500_stream STREAMS[]
            = { { MUX_OBJECT_DETECTION_STREAM, RS2_STREAM_OBJECT_DETECTION },
                { MUX_OCCUPANCY_STREAM, RS2_STREAM_OCCUPANCY },
                { MUX_LPCL_STREAM, RS2_STREAM_LABELED_POINT_CLOUD },
                { MUX_POINT_CLOUD_STREAM, RS2_STREAM_POINT_CLOUD, { RS2_FORMAT_XYZ32F, RS2_FORMAT_XYZRGB32F } },
                { MUX_DEPTH_STREAM, RS2_STREAM_DEPTH, { RS2_FORMAT_Z16 } },
                { MUX_COLOR_STREAM, RS2_STREAM_COLOR, { RS2_FORMAT_YUYV, RS2_FORMAT_NV12 } } };
        // The camera's format code of `format` on stream `id`; throws when the stream has no such format
        inline uint8_t stream_format_code( uint32_t id, rs2_format format )
        {
            for( auto const & s : STREAMS )
                for( uint8_t code = 0; code < FORMATS_PER_STREAM; ++code )
                    if( s.id == id && s.formats[code] == format )
                        return code;
            throw invalid_value_exception( rsutils::string::from() << "Stream " << id << " has no format " << rs2_format_to_string( format ) );
        }
        // How long a camera that is not ready (a Mapping switch draining) is retried
        const std::chrono::milliseconds MUX_NOT_READY_TIMEOUT{ 1500 };
        // How long, and how often, a pose stop polls the state until the camera has stopped its tracker
        const std::chrono::milliseconds MUX_POSE_STOP_TIMEOUT{ 3000 };
        const std::chrono::milliseconds MUX_POSE_STOP_POLL{ 20 };
        // How long, and how often, a Perception open polls GET_PROFILES until the camera runs the opened streams
        const std::chrono::milliseconds STREAMS_START_TIMEOUT{ 1500 };
        const std::chrono::milliseconds STREAMS_START_POLL{ 100 };
        enum d500_mux_action : uint32_t
        {
            MUX_SET_ENABLE = 1,
            MUX_GET_STATE = 2,
            MUX_ENABLE_WITH_PROFILE = 6,  // 8-byte profile ( format << 48 ) | ( width << 32 ) | ( height << 16 ) | fps, echoed in the reply
            MUX_GET_PROFILES = 7,  // stream id or 0 for all; the reply is a u32 count and that many d500_stream_record
        };
        struct d500_mux_state
        {
            uint32_t requested;
            uint32_t applied;
            uint32_t capture_active;
        };

        enum d500_stream_state : uint32_t { STREAM_INACTIVE = 0, STREAM_REQUESTED = 1, STREAM_APPLIED = 2 };
        // A GET_PROFILES record; format codes are per stream id
#pragma pack( push, 1 )
        struct d500_stream_record
        {
            uint32_t stream_id;
            uint32_t state;
            uint16_t width;
            uint16_t height;
            uint16_t fps;
            uint16_t format;
        };
#pragma pack( pop )
        const size_t MAX_STREAM_RECORDS = 7;
        const int GET_PROFILES_XU_LEN = sizeof( uint32_t ) + MAX_STREAM_RECORDS * sizeof( d500_stream_record );  // USB: u32 count, the records, zero padding

        // A GET_PROFILES reply without the opcode echo: u32 count, then the records
        inline std::vector< d500_stream_record > parse_stream_records( const std::vector< uint8_t > & reply )
        {
            if( reply.empty() )  // FW without GET_PROFILES
                return {};
            uint32_t count = 0;
            if( reply.size() >= sizeof( count ) )
                std::memcpy( &count, reply.data(), sizeof( count ) );
            if( reply.size() < sizeof( count ) + size_t( count ) * sizeof( d500_stream_record ) )
                throw invalid_value_exception( "GET_PROFILES reply is malformed" );
            auto const first = reinterpret_cast< const d500_stream_record * >( reply.data() + sizeof( count ) );
            return { first, first + count };
        }

        inline std::string d500_fw_cmd2str(const d500_fw_cmd state)
        {
            switch (state)
            {
                ENUM2STR(HKR_THERMAL_COMPENSATION);
                ENUM2STR(SAFETY_PRESET_READ);
                ENUM2STR(SAFETY_PRESET_WRITE);
                ENUM2STR(APM_STROBE_SET);
                ENUM2STR(APM_STROBE_GET);
                ENUM2STR(SET_HKR_CONFIG_TABLE);
                ENUM2STR(GET_HKR_CONFIG_TABLE);
                ENUM2STR(CALIBRESTOREEPROM);
                ENUM2STR(RGB_TNR);
                ENUM2STR(TRACKER_OVERLAY);
                ENUM2STR(GET_FW_LOGS);
                ENUM2STR(SET_CALIB_MODE);
                ENUM2STR(GET_CALIB_STATUS);
            default:
                return ( rsutils::string::from() << "Unrecognized D500 FW command " << state );
            }
        }

        //TODO
        //static std::map<uint16_t, std::string> d500_device_to_fw_min_version = {
        //    {D585_LEGACY_PID, "0.0.0.0"},
        //    {D585S_PID, "0.0.0.0"},
        //    {D585S_RECOVERY_PID , "0.0.0.0"}
        //};

        bool d500_try_fetch_usb_device(std::vector<platform::usb_device_info>& devices,
            const platform::uvc_device_info& info, platform::usb_device_info& result);
        
        namespace d500_gvd_offsets {
            constexpr size_t version_offset = 0;
            constexpr size_t payload_size_offset = 0x2;
            constexpr size_t crc32_offset = 0x4;
            constexpr size_t rgb_sensor = 0x47;
            constexpr size_t imu_sensor = 0x49;
            constexpr size_t active_projector = 0x4a;
            constexpr size_t is_camera_locked_offset = 0xc2;
            constexpr size_t imu_type = 0x1e2;  // offset for start of string uint8_t[8]
            constexpr size_t optical_module_serial_offset = 0x54;
            constexpr size_t mb_module_serial_offset = 0x7a;
            constexpr size_t fw_version_offset = 0xba;
            constexpr size_t safety_sw_suite_version_offset = 0x10F;
        }  // namespace d500_gvd_offsets

        struct d500_gvd_parsed_fields
        {
            uint8_t gvd_version[2];
            uint16_t payload_size;
            uint32_t crc32; 
            std::string optical_module_sn;
            std::string mb_module_sn;
            std::string fw_version;
            std::string safety_sw_suite_version;
            std::string imu_type;
        };

        enum class d500_calibration_table_id
        {
            depth_eeprom_toc_id = 0xb0,
            module_info_id = 0x1b1,
            rgb_lens_shading_id = 0xb2,
            left_lens_shading_id = 0x1b3,
            right_lens_shading_id = 0x2b3,
            depth_calibration_id = 0xb4,
            left_x_lut_id = 0xb5,
            left_y_lut_id = 0xb6,
            right_x_lut_id = 0xb7,
            right_y_lut_id = 0xb8,
            rgb_calibration_id = 0xb9,
            rgb_lut_id = 0xba,
            imu_calibration_id = 0xbb,
            stream_pipe_config_id = 0xbe,
            safety_presets_table_id = 0xc0da,
            safety_preset_id = 0xc0db,
            safety_interface_cfg_id = 0xc0dc,
            calib_cfg_id = 0xc0dd,
            app_config_table_id = 0xc0de,
            frame_sequence_id = 0xc0e0,
            projector_laser_id = 0xc0e8,
            max_id = -1
        };

        struct d500_undist_configuration
        {
            uint32_t     fx;
            uint32_t     fy;
            uint32_t     x0;
            uint32_t     y0;
            uint32_t     x_shift_in;
            uint32_t     y_shift_in;
            uint32_t     x_scale_in;
            uint32_t     y_scale_in;

            std::string to_string() const;
        };

        // Calibration implemented according to version 3.1
        struct mini_intrinsics
        {
            uint16_t    image_width;    /**< Width of the image in pixels */
            uint16_t    image_height;   /**< Height of the image in pixels */
            float       ppx;            /**< Horizontal coordinate of the principal point of the image, as a pixel offset from the left edge */
            float       ppy;            /**< Vertical coordinate of the principal point of the image, as a pixel offset from the top edge */
            float       fx;             /**< Focal length of the image plane, as a multiple of pixel width */
            float       fy;             /**< Focal length of the image plane, as a multiple of pixel height */

            std::string to_string() const;
        };

        // These are the possible values for the calibration table 'distortion_model' field
        enum class d500_calibration_distortion
        {
            none = 0,
            brown = 1,
            brown_and_fisheye = 2
        };

        struct single_sensor_coef_table
        {
            mini_intrinsics           base_instrinsics;
            uint32_t                  distortion_non_parametric;
            d500_calibration_distortion distortion_model;
            float distortion_coeffs[13];  // [k1,k2,p1,p2,k3] for Brown, followed by [k1,k2,k3,k4] with fisheye
            uint8_t                   reserved[4];
            float                     radial_distortion_lut_range_degs;
            float                     radial_distortion_lut_focal_length;
            d500_undist_configuration undist_config;
            float3x3                  rotation_matrix;

            std::string to_string() const;
        };

        struct d500_coefficients_table
        {
            table_header              header;
            single_sensor_coef_table  left_coefficients_table;
            single_sensor_coef_table  right_coefficients_table;
            float                     baseline;                   //  the baseline between the cameras in mm units
            uint8_t                   translation_dir;
            uint8_t                   realignment_essential;     // 1/0 - indicates whether the vertical alignment
                                                                  // is required to avoid overflow in the REC buffer
            int16_t                   vertical_shift;             // in pixels
            mini_intrinsics           rectified_intrinsics;
            uint8_t                   reserved[148];

            std::string to_string() const;
        };

        struct d500_rgb_calibration_table
        {
            table_header              header;
            single_sensor_coef_table  rgb_coefficients_table;
            float3                    translation_rect;           // Translation vector for rectification
            mini_intrinsics           rectified_intrinsics;
            uint8_t                   reserved[48];
        };

        rs2_intrinsics get_d500_intrinsic_by_resolution(const std::vector<uint8_t>& raw_data, d500_calibration_table_id table_id, 
            uint32_t width, uint32_t height, bool is_symmetrization_enabled = false);
        rs2_intrinsics get_d500_depth_intrinsic_by_resolution(const std::vector<uint8_t>& raw_data, 
            uint32_t width, uint32_t height, bool is_symmetrization_enabled = false);
        rs2_intrinsics get_d500_color_intrinsic_by_resolution(const std::vector<uint8_t>& raw_data, uint32_t width, uint32_t height);
        pose get_d500_color_stream_extrinsic(const std::vector<uint8_t>& raw_data);

        struct d500_stream_pipe_config_table
        {
            table_header    header;
            uint8_t         is_depth_symmetrization_enabled;
            uint8_t         is_color_symmetrization_enabled;
            uint8_t         is_depth_vertical_alignment_enabled;
            uint8_t         reserved[237];
        };

        enum class d500_calib_location
        {
            d500_calib_eeprom          = 0,
            d500_calib_flash_memory    = 1,
            d500_calib_ram_memory      = 2
        };

        enum class d500_calib_type
        {
            d500_calib_dynamic = 0,
            d500_calib_gold    = 1
        };

        enum d500_notification_types { // enam literal names received from HKR team [RSDEV-643]
            EHU_IDX_START                      = 0U,
            EHU_IDX_CAN_FD_INT1                = 0U,
            EHU_IDX_CAN_FD_MEM_CORR_ERR        = 1U,
            EHU_IDX_CAN_FD_NON_FATAL_ERR       = 2U,
            EHU_IDX_CCU_ERR                    = 3U,
            EHU_IDX_TOP_CONFIG_NOC_MISSION_ERR = 4U,
            EHU_IDX_TOP_CONFIG_NOC_LATENT_ERR  = 5U,
            EHU_IDX_TOP_CONFIG_NOC_WDT_ERR     = 6U,
            EHU_IDX_CPU_WDT_INTR_0             = 7U,
            EHU_IDX_CPU_WDT_INTR_1             = 8U,
            EHU_IDX_CPU_WDT_INTR_2             = 9U,
            EHU_IDX_CPU_WDT_INTR_3             = 10U,
            EHU_IDX_CPU_WDT_SYS_RST_0          = 11U,
            EHU_IDX_CPU_WDT_SYS_RST_1          = 12U,
            EHU_IDX_CPU_WDT_SYS_RST_2          = 13U,
            EHU_IDX_CPU_WDT_SYS_RST_3          = 14U,
            EHU_IDX_CPU_MEM_CORR_ERR           = 15U,
            EHU_IDX_CPU_MEM_NON_FATAL_ERR      = 16U,
            EHU_IDX_CPU_MEM_FATAL_ERR          = 17U,
            EHU_IDX_CPU_NOC_MISSION_ERR        = 18U,
            EHU_IDX_CPU_NOC_LATENT_ERR         = 19U,
            EHU_IDX_CPU_EXTERRIRQ              = 20U,
            EHU_IDX_CPU_INTERRIRQ              = 21U,
            EHU_IDX_GIC_ECC_FATAL              = 22U,
            EHU_IDX_TOP_DATA_NOC_MISSION_ERR   = 23U,
            EHU_IDX_TOP_DATA_NOC_LATENT_ERR    = 24U,
            EHU_IDX_TOP_DATA_NOC_WDT_ERR       = 25U,
            EHU_IDX_LPDDR_INTERNAL_FATAL_ERR   = 26U,
            EHU_IDX_LPDDR_DFI_ECC_CORR_ERR     = 27U,
            EHU_IDX_DSP_RST_REQ                = 28U,
            EHU_IDX_DSP_PFATAL_ERR             = 29U,
            EHU_IDX_DSP_MEM_CORR_ERR           = 30U,
            EHU_IDX_DSP_MEM_NON_FATAL_ERR      = 31U,
            EHU_IDX_DSP_MEM_FATAL_ERR          = 32U,
            EHU_IDX_EHU_WDT0_ERR               = 33U,
            EHU_IDX_EHU_WDT1_ERR               = 34U,
            EHU_IDX_EHU_WDT2_ERR               = 35U,
            EHU_IDX_EHU_WDT3_ERR               = 36U,
            EHU_IDX_EHU_WDT4_ERR               = 37U,
            EHU_IDX_EHU_WDT5_ERR               = 38U,
            EHU_IDX_EHU_WDT6_ERR               = 39U,
            EHU_IDX_ETH_SBD_SFTY_CE_INTR       = 40U,
            EHU_IDX_ETH_SBD_SFTY_UE_INTR       = 41U,
            EHU_IDX_ENC0_MEM_NON_FATAL_ERR     = 42U,
            EHU_IDX_ENC1_MEM_NON_FATAL_ERR     = 43U,
            EHU_IDX_HIF_UC_PFATAL_ERR          = 44U,
            EHU_IDX_HIF_UC_WDT_ERR             = 45U,
            EHU_IDX_HIF_MEM_NON_FATAL_ERR      = 46U,
            EHU_IDX_HIF_NOC_MISSION_ERR        = 47U,
            EHU_IDX_HIF_NOC_LATENT_ERR         = 48U,
            EHU_IDX_HOM_MEM_CORR_ERR           = 49U,
            EHU_IDX_HOM_MEM_NON_FATAL_ERR      = 50U,
            EHU_IDX_HOM_MEM_FATAL_ERR          = 51U,
            EHU_IDX_IPU_IS_MEM_CORR_ERR        = 52U,
            EHU_IDX_IPU_IS_MEM_NON_FATAL_ERR   = 53U,
            EHU_IDX_IPU_IS_MEM_FATAL_ERR       = 54U,
            EHU_IDX_IPU_IS_NOC_MISSION_ERR     = 55U,
            EHU_IDX_IPU_IS_NOC_LATENT_ERR      = 56U,
            EHU_IDX_IPU_PS_MEM_CORR_ERR        = 57U,
            EHU_IDX_IPU_PS_MEM_NON_FATAL_ERR   = 58U,
            EHU_IDX_IPU_PS_MEM_FATAL_ERR       = 59U,
            EHU_IDX_IPU_PS_NOC_MISSION_ERR     = 60U,
            EHU_IDX_IPU_PS_NOC_LATENT_ERR      = 61U,
            EHU_IDX_IPU_IS_UCNT_WDT            = 62U,
            EHU_IDX_IPU_PS_UCNT_WDT            = 63U,
            EHU_IDX_IPU_IS_DPHYRX_CORR_ERR     = 64U,
            EHU_IDX_IPU_IS_DPHYRX_UNCORR_ERR   = 65U,
            EHU_IDX_IPU_IS_UC_PFATAL_ERR       = 66U,
            EHU_IDX_IPU_PS_UC_PFATAL_ERR       = 67U,
            EHU_IDX_MGCI_MEM_CORR_ERR          = 68U,
            EHU_IDX_MGCI_MEM_NON_FATAL_ERR     = 69U,
            EHU_IDX_MGCI_MEM_FATAL_ERR         = 70U,
            EHU_IDX_MGCI_NOC_MISSION_ERR       = 71U,
            EHU_IDX_MGCI_NOC_LATENT_ERR        = 72U,
            EHU_IDX_MGCI_IRQ                   = 73U,
            EHU_IDX_MGCV_MEM_CORR_ERR          = 74U,
            EHU_IDX_MGCV_MEM_NON_FATAL_ERR     = 75U,
            EHU_IDX_MGCV_MEM_FATAL_ERR         = 76U,
            EHU_IDX_MGCV_NOC_MISSION_ERR       = 77U,
            EHU_IDX_MGCV_NOC_LATENT_ERR        = 78U,
            EHU_IDX_MGCV_IRQ                   = 79U,
            EHU_IDX_HIF_MIPI_CSI_DIAG_INTER0   = 80U,
            EHU_IDX_HIF_MIPI_CSI_DIAG_INTER1   = 81U,
            EHU_IDX_OPT_ECC_CORR_INT           = 82U,
            EHU_IDX_OPT_ECC_UNCORR_INT         = 83U,
            EHU_IDX_PCIE_SS_CFG_SF_CORR        = 84U,
            EHU_IDX_PCIE_SS_CFG_SF_UNCORR      = 85U,
            EHU_IDX_PCIE_ETH_MEM_CORR_ERR      = 86U,
            EHU_IDX_PCIE_ETH_MEM_NON_FATAL_ERR = 87U,
            EHU_IDX_PCIE_ETH_MEM_FATAL_ERR     = 88U,
            EHU_IDX_PCIE_ETH_NOC_MISSION_ERR   = 89U,
            EHU_IDX_PCIE_ETH_NOC_LATENT_ERR    = 90U,
            EHU_IDX_SPARE1                     = 91U,
            EHU_IDX_CCU_PVT_INTR_1             = 92U,
            EHU_IDX_CCU_PVT_INTR_2             = 93U,
            EHU_IDX_CPU_PVT_INTR_1             = 94U,
            EHU_IDX_CPU_PVT_INTR_2             = 95U,
            EHU_IDX_HIF_PVT_INTR_1             = 96U,
            EHU_IDX_HIF_PVT_INTR_2             = 97U,
            EHU_IDX_HOM_PVT_INTR_1             = 98U,
            EHU_IDX_HOM_PVT_INTR_2             = 99U,
            EHU_IDX_IPU_PVT_INTR_1             = 100U,
            EHU_IDX_IPU_PVT_INTR_2             = 101U,
            EHU_IDX_NCL_PVT_INTR_1             = 102U,
            EHU_IDX_NCL_PVT_INTR_2             = 103U,
            EHU_IDX_PVT_NCL_TOP_0_INTR_1       = 104U,
            EHU_IDX_PVT_NCL_TOP_0_INTR_2       = 105U,
            EHU_IDX_PVT_NCL_TOP_1_INTR_1       = 106U,
            EHU_IDX_SPARE2                     = 107U,
            EHU_IDX_PVT_NCL_TOP_1_INTR_2       = 108U,
            EHU_IDX_SDIO_MEM_CORR_ERR          = 109U,
            EHU_IDX_SIO_MEM_NON_FATAL_ERR      = 110U,
            EHU_IDX_SDP_MEM_CORR_ERR           = 111U,
            EHU_IDX_SDP_MEM_NON_FATAL_ERR      = 112U,
            EHU_IDX_SDP_MEM_FATAL_ERR          = 113U,
            EHU_IDX_SDP_NOC_MISSION_ERR        = 114U,
            EHU_IDX_SDP_NOC_LATENT_ERR         = 115U,
            EHU_IDX_SDP_IRQ                    = 116U,
            EHU_IDX_USB_MEM_NON_FATAL_ERR      = 117U,
            EHU_IDX_USB_MEM_FATAL_ERR          = 118U,
            EHU_IDX_PCIE_SS_APP_PARITY_ERR     = 119U,
            EHU_IDX_OPT_BOOT_ERR               = 120U,
            EHU_IDX_OPT_PARITY_ERR             = 121U,
            EHU_IDX_EHU_LOCK                   = 122U,
            EHU_IDX_SW_OS_EXCEPTION            = 123U,
            EHU_IDX_SF_OS_EXCEPTION            = 124U,
            EHU_IDX_FLASH_DATA_CRC_ERR         = 125U,
            EHU_IDX_FRAME_DELAY_ERR            = 126U,
            EHU_IDX_DSP_UP_CHECKSUM_ERR        = 127U,
            EHU_IDX_SN_NOT_MATCHED             = 128U,
            EHU_IDX_FLASH_ACCESS_ERR           = 129U,
            EHU_IDX_OHM_ACCESS_ERR             = 130U,
            EHU_IDX_I2C_PORT_ERR               = 131U,
            EHU_IDX_SYS_IPC_ERR                = 132U,
            EHU_IDX_PIPE_BUILD_ERR             = 133U,
            EHU_IDX_PIPE_START_ERR             = 134U,
            EHU_IDX_PIPE_RUN_ERR               = 135U,
            EHU_IDX_PIPE_STOP_ERR              = 136U,
            EHU_IDX_PIPE_TASK_TIMEOUT_ERR      = 137U,
            EHU_IDX_POT_FAIL                   = 138U,
            EHU_IDX_IPU_SW_FUNCTION_ERR        = 139U,
            EHU_IDX_APM_COMM_ERR               = 140U,
            EHU_IDX_THERMAL_OHM_WARNING        = 141U,
            EHU_IDX_THERMAL_MB_WARNING         = 142U,
            EHU_IDX_THERMAL_PASSIVE            = 143U,
            EHU_IDX_THERMAL_OHM_STOP           = 144U,
            EHU_IDX_THERMAL_MB_STOP            = 145U,
            EHU_IDX_THERMAL_SENSOR_FAILURE     = 146U,
            EHU_IDX_THERMAL_ACTUATOR_FAILURE   = 147U,
            EHU_IDX_CRITICAL_THERMAL_KILL      = 148U,
            EHU_IDX_SEGMENTATION_ACTIVATION    = 149U,
            EHU_IDX_SEGMENTATION_INFERENCE     = 150U,
            EHU_IDX_SEGMENTATION_MASK_TIMEOUT  = 151U,
        };

        const std::map< int, std::string > d500_fw_error_report = { // Received from HKR team [RSDEV-643]
            { EHU_IDX_START, "NO ERROR" },
            { EHU_IDX_CAN_FD_INT1, "CAN FD INT1 ERROR" },
            { EHU_IDX_CAN_FD_MEM_CORR_ERR, "CAN FD MEM CORR ERROR" },
            { EHU_IDX_CAN_FD_NON_FATAL_ERR, "CAN FD NON FATAL ERROR" },
            { EHU_IDX_CCU_ERR, "CCU ERROR" },
            { EHU_IDX_TOP_CONFIG_NOC_MISSION_ERR, "TOP CONFIG NOC MISSION ERROR" },
            { EHU_IDX_TOP_CONFIG_NOC_LATENT_ERR, "TOP CONFIG NOC LATENT ERROR" },
            { EHU_IDX_TOP_CONFIG_NOC_WDT_ERR, "TOP CONFIG NOC WDT ERROR" },
            { EHU_IDX_CPU_WDT_INTR_0, "CPU WDT INTR 0 ERROR" },
            { EHU_IDX_CPU_WDT_INTR_1, "CPU WDT INTR 1 ERROR" },
            { EHU_IDX_CPU_WDT_INTR_2, "CPU WDT INTR 2 ERROR" },
            { EHU_IDX_CPU_WDT_INTR_3, "CPU WDT INTR 3 ERROR" },
            { EHU_IDX_CPU_WDT_SYS_RST_0, "CPU WDT SYS RST 0 ERROR" },
            { EHU_IDX_CPU_WDT_SYS_RST_1, "CPU WDT SYS RST 1 ERROR" },
            { EHU_IDX_CPU_WDT_SYS_RST_2, "CPU WDT SYS RST 2 ERROR" },
            { EHU_IDX_CPU_WDT_SYS_RST_3, "CPU WDT SYS RST 3 ERROR" },
            { EHU_IDX_CPU_MEM_CORR_ERR, "CPU MEM CORR ERROR" },
            { EHU_IDX_CPU_MEM_NON_FATAL_ERR, "CPU MEM NON FATAL ERROR" },
            { EHU_IDX_CPU_MEM_FATAL_ERR, "CPU MEM FATAL ERROR" },
            { EHU_IDX_CPU_NOC_MISSION_ERR, "CPU NOC MISSION ERROR" },
            { EHU_IDX_CPU_NOC_LATENT_ERR, "CPU NOC LATENT ERROR" },
            { EHU_IDX_CPU_EXTERRIRQ, "CPU EXTERRIRQ ERROR" },
            { EHU_IDX_CPU_INTERRIRQ, "CPU INTERRIRQ ERROR" },
            { EHU_IDX_GIC_ECC_FATAL, "GIC ECC FATAL ERROR" },
            { EHU_IDX_TOP_DATA_NOC_MISSION_ERR, "TOP DATA NOC MISSION ERROR" },
            { EHU_IDX_TOP_DATA_NOC_LATENT_ERR, "TOP DATA NOC LATENT ERROR" },
            { EHU_IDX_TOP_DATA_NOC_WDT_ERR, "TOP DATA NOC WDT ERROR" },
            { EHU_IDX_LPDDR_INTERNAL_FATAL_ERR, "LPDDR INTERNAL FATAL ERROR" },
            { EHU_IDX_LPDDR_DFI_ECC_CORR_ERR, "LPDDR DFI ECC CORR ERROR" },
            { EHU_IDX_DSP_RST_REQ, "DSP RESET REQUEST" },
            { EHU_IDX_DSP_PFATAL_ERR, "DSP PFATAL ERROR" },
            { EHU_IDX_DSP_MEM_CORR_ERR, "DSP MEM CORR ERROR" },
            { EHU_IDX_DSP_MEM_NON_FATAL_ERR, "DSP MEM NON FATAL ERROR" },
            { EHU_IDX_DSP_MEM_FATAL_ERR, "DSP MEM FATAL ERROR" },
            { EHU_IDX_EHU_WDT0_ERR, "EHU WDT0 ERROR" },
            { EHU_IDX_EHU_WDT1_ERR, "EHU WDT1 ERROR" },
            { EHU_IDX_EHU_WDT2_ERR, "EHU WDT2 ERROR" },
            { EHU_IDX_EHU_WDT3_ERR, "EHU WDT3 ERROR" },
            { EHU_IDX_EHU_WDT4_ERR, "EHU WDT4 ERROR" },
            { EHU_IDX_EHU_WDT5_ERR, "EHU WDT5 ERROR" },
            { EHU_IDX_EHU_WDT6_ERR, "EHU WDT6 ERROR" },
            { EHU_IDX_ETH_SBD_SFTY_CE_INTR, "ETH SBD SFTY CE INTR ERROR" },
            { EHU_IDX_ETH_SBD_SFTY_UE_INTR, "ETH SBD SFTY UE INTR ERROR" },
            { EHU_IDX_ENC0_MEM_NON_FATAL_ERR, "ENC0 MEM NON FATAL ERROR" },
            { EHU_IDX_ENC1_MEM_NON_FATAL_ERR, "ENC1 MEM NON FATAL ERROR" },
            { EHU_IDX_HIF_UC_PFATAL_ERR, "HIF UC PFATAL ERROR" },
            { EHU_IDX_HIF_UC_WDT_ERR, "HIF UC WDT ERROR" },
            { EHU_IDX_HIF_MEM_NON_FATAL_ERR, "HIF MEM NON FATAL ERROR" },
            { EHU_IDX_HIF_NOC_MISSION_ERR, "HIF NOC MISSION ERROR" },
            { EHU_IDX_HIF_NOC_LATENT_ERR, "HIF NOC LATENT ERROR" },
            { EHU_IDX_HOM_MEM_CORR_ERR, "HOM MEM CORR ERROR" },
            { EHU_IDX_HOM_MEM_NON_FATAL_ERR, "HOM MEM NON FATAL ERROR" },
            { EHU_IDX_HOM_MEM_FATAL_ERR, "HOM MEM FATAL ERROR" },
            { EHU_IDX_IPU_IS_MEM_CORR_ERR, "IPU IS MEM CORR ERROR" },
            { EHU_IDX_IPU_IS_MEM_NON_FATAL_ERR, "IPU IS MEM NON FATAL ERROR" },
            { EHU_IDX_IPU_IS_MEM_FATAL_ERR, "IPU IS MEM FATAL ERROR" },
            { EHU_IDX_IPU_IS_NOC_MISSION_ERR, "IPU IS NOC MISSION ERROR" },
            { EHU_IDX_IPU_IS_NOC_LATENT_ERR, "IPU IS NOC LATENT ERROR" },
            { EHU_IDX_IPU_PS_MEM_CORR_ERR, "IPU PS MEM CORR ERROR" },
            { EHU_IDX_IPU_PS_MEM_NON_FATAL_ERR, "IPU PS MEM NON FATAL ERROR" },
            { EHU_IDX_IPU_PS_MEM_FATAL_ERR, "IPU PS MEM FATAL ERROR" },
            { EHU_IDX_IPU_PS_NOC_MISSION_ERR, "IPU PS NOC MISSION ERROR" },
            { EHU_IDX_IPU_PS_NOC_LATENT_ERR, "IPU PS NOC LATENT ERROR" },
            { EHU_IDX_IPU_IS_UCNT_WDT, "IPU IS UCNT WDT ERROR" },
            { EHU_IDX_IPU_PS_UCNT_WDT, "IPU PS UCNT WDT ERROR" },
            { EHU_IDX_IPU_IS_DPHYRX_CORR_ERR, "IPU IS DPHYRX CORR ERROR" },
            { EHU_IDX_IPU_IS_DPHYRX_UNCORR_ERR, "IPU IS DPHYRX UNCORR ERROR" },
            { EHU_IDX_IPU_IS_UC_PFATAL_ERR, "IPU IS UC PFATAL ERROR" },
            { EHU_IDX_IPU_PS_UC_PFATAL_ERR, "IPU PS UC PFATAL ERROR" },
            { EHU_IDX_MGCI_MEM_CORR_ERR, "MGCI MEM CORR ERROR" },
            { EHU_IDX_MGCI_MEM_NON_FATAL_ERR, "MGCI MEM NON FATAL ERROR" },
            { EHU_IDX_MGCI_MEM_FATAL_ERR, "MGCI MEM FATAL ERROR" },
            { EHU_IDX_MGCI_NOC_MISSION_ERR, "MGCI NOC MISSION ERROR" },
            { EHU_IDX_MGCI_NOC_LATENT_ERR, "MGCI NOC LATENT ERROR" },
            { EHU_IDX_MGCI_IRQ, "MGCI IRQ ERROR" },
            { EHU_IDX_MGCV_MEM_CORR_ERR, "MGCV MEM CORR ERROR" },
            { EHU_IDX_MGCV_MEM_NON_FATAL_ERR, "MGCV MEM NON FATAL ERROR" },
            { EHU_IDX_MGCV_MEM_FATAL_ERR, "MGCV MEM FATAL ERROR" },
            { EHU_IDX_MGCV_NOC_MISSION_ERR, "MGCV NOC MISSION ERROR" },
            { EHU_IDX_MGCV_NOC_LATENT_ERR, "MGCV NOC LATENT ERROR" },
            { EHU_IDX_MGCV_IRQ, "MGCV IRQ ERROR" },
            { EHU_IDX_HIF_MIPI_CSI_DIAG_INTER0, "HIF MIPI CSI DIAG INTER0 ERROR" },
            { EHU_IDX_HIF_MIPI_CSI_DIAG_INTER1, "HIF MIPI CSI DIAG INTER1 ERROR" },
            { EHU_IDX_OPT_ECC_CORR_INT, "OPT ECC CORR INT ERROR" },
            { EHU_IDX_OPT_ECC_UNCORR_INT, "OPT ECC UNCORR INT ERROR" },
            { EHU_IDX_PCIE_SS_CFG_SF_CORR, "PCIE SS CFG SF CORR ERROR" },
            { EHU_IDX_PCIE_SS_CFG_SF_UNCORR, "PCIE SS CFG SF UNCORR ERROR" },
            { EHU_IDX_PCIE_ETH_MEM_CORR_ERR, "PCIE ETH MEM CORR ERROR" },
            { EHU_IDX_PCIE_ETH_MEM_NON_FATAL_ERR, "PCIE ETH MEM NON FATAL ERROR" },
            { EHU_IDX_PCIE_ETH_MEM_FATAL_ERR, "PCIE ETH MEM FATAL ERROR" },
            { EHU_IDX_PCIE_ETH_NOC_MISSION_ERR, "PCIE ETH NOC MISSION ERROR" },
            { EHU_IDX_PCIE_ETH_NOC_LATENT_ERR, "PCIE ETH NOC LATENT ERROR" },
            { EHU_IDX_SPARE1, "SPARE1 ERROR" },
            { EHU_IDX_CCU_PVT_INTR_1, "CCU PVT INTR 1 ERROR" },
            { EHU_IDX_CCU_PVT_INTR_2, "CCU PVT INTR 2 ERROR" },
            { EHU_IDX_CPU_PVT_INTR_1, "CPU PVT INTR 1 ERROR" },
            { EHU_IDX_CPU_PVT_INTR_2, "CPU PVT INTR 2 ERROR" },
            { EHU_IDX_HIF_PVT_INTR_1, "HIF PVT INTR 1 ERROR" },
            { EHU_IDX_HIF_PVT_INTR_2, "HIF PVT INTR 2 ERROR" },
            { EHU_IDX_HOM_PVT_INTR_1, "HOM PVT INTR 1 ERROR" },
            { EHU_IDX_HOM_PVT_INTR_2, "HOM PVT INTR 2 ERROR" },
            { EHU_IDX_IPU_PVT_INTR_1, "IPU PVT INTR 1 ERROR" },
            { EHU_IDX_IPU_PVT_INTR_2, "IPU PVT INTR 2 ERROR" },
            { EHU_IDX_NCL_PVT_INTR_1, "NCL PVT INTR 1 ERROR" },
            { EHU_IDX_NCL_PVT_INTR_2, "NCL PVT INTR 2 ERROR" },
            { EHU_IDX_PVT_NCL_TOP_0_INTR_1, "PVT NCL TOP 0 INTR 1 ERROR" },
            { EHU_IDX_PVT_NCL_TOP_0_INTR_2, "PVT NCL TOP 0 INTR 2 ERROR" },
            { EHU_IDX_PVT_NCL_TOP_1_INTR_1, "PVT NCL TOP 1 INTR 1 ERROR" },
            { EHU_IDX_SPARE2, "SPARE2 ERROR" },
            { EHU_IDX_PVT_NCL_TOP_1_INTR_2, "PVT NCL TOP 1 INTR 2 ERROR" },
            { EHU_IDX_SDIO_MEM_CORR_ERR, "SDIO MEM CORR ERROR" },
            { EHU_IDX_SIO_MEM_NON_FATAL_ERR, "SIO MEM NON FATAL ERROR" },
            { EHU_IDX_SDP_MEM_CORR_ERR, "SDP MEM CORR ERROR" },
            { EHU_IDX_SDP_MEM_NON_FATAL_ERR, "SDP MEM NON FATAL ERROR" },
            { EHU_IDX_SDP_MEM_FATAL_ERR, "SDP MEM FATAL ERROR" },
            { EHU_IDX_SDP_NOC_MISSION_ERR, "SDP NOC MISSION ERROR" },
            { EHU_IDX_SDP_NOC_LATENT_ERR, "SDP NOC LATENT ERROR" },
            { EHU_IDX_SDP_IRQ, "SDP IRQ ERROR" },
            { EHU_IDX_USB_MEM_NON_FATAL_ERR, "USB MEM NON FATAL ERROR" },
            { EHU_IDX_USB_MEM_FATAL_ERR, "USB MEM FATAL ERROR" },
            { EHU_IDX_PCIE_SS_APP_PARITY_ERR, "PCIE SS APP PARITY ERROR" },
            { EHU_IDX_OPT_BOOT_ERR, "OPT BOOT ERROR" },
            { EHU_IDX_OPT_PARITY_ERR, "OPT PARITY ERROR" },
            { EHU_IDX_EHU_LOCK, "EHU LOCK ERROR" },
            { EHU_IDX_SW_OS_EXCEPTION, "SW OS EXCEPTION ERROR" },
            { EHU_IDX_SF_OS_EXCEPTION, "SF OS EXCEPTION ERROR" },
            { EHU_IDX_FLASH_DATA_CRC_ERR, "FLASH DATA CRC ERROR" },
            { EHU_IDX_FRAME_DELAY_ERR, "FRAME DELAY ERROR" },
            { EHU_IDX_DSP_UP_CHECKSUM_ERR, "DSP UP CHECKSUM ERROR" },
            { EHU_IDX_SN_NOT_MATCHED, "SN NOT MATCHED" },
            { EHU_IDX_FLASH_ACCESS_ERR, "FLASH ACCESS ERROR" },
            { EHU_IDX_OHM_ACCESS_ERR, "OHM ACCESS ERROR" },
            { EHU_IDX_I2C_PORT_ERR, "I2C PORT ERROR" },
            { EHU_IDX_SYS_IPC_ERR, "SYS IPC ERROR" },
            { EHU_IDX_PIPE_BUILD_ERR, "PIPE BUILD ERROR" },
            { EHU_IDX_PIPE_START_ERR, "PIPE START ERROR" },
            { EHU_IDX_PIPE_RUN_ERR, "PIPE RUN ERROR" },
            { EHU_IDX_PIPE_STOP_ERR, "PIPE STOP ERROR" },
            { EHU_IDX_PIPE_TASK_TIMEOUT_ERR, "PIPE TASK TIMEOUT ERROR" },
            { EHU_IDX_POT_FAIL, "POT FAIL" },
            { EHU_IDX_IPU_SW_FUNCTION_ERR, "IPU SW FUNCTION ERROR" },
            { EHU_IDX_APM_COMM_ERR, "APM COMMUNICATION FAILURE" },
            { EHU_IDX_THERMAL_OHM_WARNING, "OHM THERMAL WARNING" },
            { EHU_IDX_THERMAL_MB_WARNING, "MAIN-BOARD THERMAL WARNING" },
            { EHU_IDX_THERMAL_PASSIVE, "THERMAL LASER OFF; PASSIVE DEPTH" },
            { EHU_IDX_THERMAL_OHM_STOP, "OHM OVERTEMPERATURE; STREAMS STOPPED" },
            { EHU_IDX_THERMAL_MB_STOP, "MAIN-BOARD OVERTEMPERATURE; STREAMS STOPPED" },
            { EHU_IDX_THERMAL_SENSOR_FAILURE, "THERMAL TEMPERATURE SENSOR FAILURE" },
            { EHU_IDX_THERMAL_ACTUATOR_FAILURE, "THERMAL LASER CONTROL FAILURE" },
            { EHU_IDX_CRITICAL_THERMAL_KILL, "CRITICAL THERMAL SHUTDOWN" },
            { EHU_IDX_SEGMENTATION_ACTIVATION, "SEGMENTATION ACTIVATION FAILURE" },
            { EHU_IDX_SEGMENTATION_INFERENCE, "SEGMENTATION INFERENCE FAILURE" },
            { EHU_IDX_SEGMENTATION_MASK_TIMEOUT, "SEGMENTATION MASK TIMEOUT" },
        };

        class d500_hwmon_response : public hwmon_response_interface
        {
        public:
            enum opcodes : hwmon_response_type
            {
               SUCCESS                            =  0,
               INVALID_COMMAND                    = -1,
               INVALID_PARAM                      = -2,
               HW_NOT_READY                       = -3,  // (different from #21)
               UNAUTHORIZED_USER_ACTION           = -4,
               INTEGRITY_ERROR                    = -5,
               CRC_ERROR                          = -6,
               GPIO_PIN_NUMBER_INVALID            = -7,
               GPIO_PIN_DIRECTION_INVALID         = -8,
               ILLEGAL_ADDRESS                    = -9,
               ILLEGAL_SIZE                       = -10,
               PARAMS_TABLE_NOT_VALID             = -11,
               PARAMS_TABLE_ID_NOT_VALID          = -12,
               PARAMS_TABLE_WRONG_EXISTING_SIZE   = -13,
               SPI_READ_FAILED                    = -14,
               SPI_WRITE_FAILED                   = -15,
               TABLE_IS_EMPTY                     = -16,
               VALUE_OUT_OF_RANGE                 = -17,
               OPERATION_TIMEOUT                  = -18,
               COMMAND_NOT_SUPPORTED              = -19, // (inappropriate FW/SKU)
               INCOMPLETE_DATA                    = -20,
               SW_NOT_READY                       = -21, // (mind the difference from #3)
               RESERVED_22                        = -22,
               RESERVED_23                        = -23,
               RESERVED_24                        = -24,
               RESERVED_25                        = -25,
               RESERVED_26                        = -26,
               RESERVED_27                        = -27,
               RESERVED_28                        = -28,
               RESERVED_29                        = -29,
               RESERVED_30                        = -30,
               RESERVED_31                        = -31,
               RESERVED_32                        = -32,
               RESERVED_33                        = -33,
               RESERVED_34                        = -34,
               RESERVED_35                        = -35,
               RESERVED_36                        = -36,
               RESERVED_37                        = -37,
               RESERVED_38                        = -38,
               RESERVED_39                        = -39,
               LAST_ERROR                         = RESERVED_39 - 1, // if more error codes are added, this value should be updated
            };

            // Elaborate HW Monitor response
            const std::map<hwmon_response_type, std::string> hwmon_response_report = {
               { SUCCESS,                          "Success" },
               { INVALID_COMMAND,                  "Invalid Command" },
               { INVALID_PARAM,                    "Invalid Param" },
               { HW_NOT_READY,                     "HW Not Ready" },
               { UNAUTHORIZED_USER_ACTION,         "Unauthorized User Action" },
               { INTEGRITY_ERROR,                  "Integrity Error" },
               { CRC_ERROR,                        "CRC Error" },
               { GPIO_PIN_NUMBER_INVALID,          "GPIO Pin Number Invalid" },
               { GPIO_PIN_DIRECTION_INVALID,       "GPIO Pin Direction Invalid" },
               { ILLEGAL_ADDRESS,                  "Illegal Address" },
               { ILLEGAL_SIZE,                     "Illegal Size" },
               { PARAMS_TABLE_NOT_VALID,           "Params Table Not Valid" },
               { PARAMS_TABLE_ID_NOT_VALID,        "Params Table Id Not Valid" },
               { PARAMS_TABLE_WRONG_EXISTING_SIZE, "Params Table Wrong Existing Size" },
               { SPI_READ_FAILED,                  "Spi Read Failed" },
               { SPI_WRITE_FAILED,                 "Spi Write Failed" },
               { TABLE_IS_EMPTY,                   "Table Is Empty" },
               { VALUE_OUT_OF_RANGE,               "Value Out Of Range" },
               { OPERATION_TIMEOUT,                "Operation Timeout" },
               { COMMAND_NOT_SUPPORTED,            "Command Not Supported" },
               { INCOMPLETE_DATA,                  "Incomplete Data" },
               { SW_NOT_READY,                     "SW Not Ready" },
               { RESERVED_22,                      "Reserved 22" },
               { RESERVED_23,                      "Reserved 23" },
               { RESERVED_24,                      "Reserved 24" },
               { RESERVED_25,                      "Reserved 25" },
               { RESERVED_26,                      "Reserved 26" },
               { RESERVED_27,                      "Reserved 27" },
               { RESERVED_28,                      "Reserved 28" },
               { RESERVED_29,                      "Reserved 29" },
               { RESERVED_30,                      "Reserved 30" },
               { RESERVED_31,                      "Reserved 31" },
               { RESERVED_32,                      "Reserved 32" },
               { RESERVED_33,                      "Reserved 33" },
               { RESERVED_34,                      "Reserved 34" },
               { RESERVED_35,                      "Reserved 35" },
               { RESERVED_36,                      "Reserved 36" },
               { RESERVED_37,                      "Reserved 37" },
               { RESERVED_38,                      "Reserved 38" },
               { RESERVED_39,                      "Reserved 39" },
               { LAST_ERROR,                       "Last Error" }
            };

            virtual std::string hwmon_error2str(hwmon_response_type opcode) const override {
                if (hwmon_response_report.find(opcode) != hwmon_response_report.end())
                    return hwmon_response_report.at(opcode);
                return {};
            }

            virtual hwmon_response_type success_value() const override { return SUCCESS; };
        };

    } // namespace ds
} // namespace librealsense
