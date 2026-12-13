// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "d500-device.h"
#include <src/core/intent-device-interface.h>

#include <mutex>

namespace librealsense
{
    namespace intent
    {
        // The device stream that serves an SDK stream
        struct branch
        {
            rs2_stream stream;
            int index;
            uint8_t sensor_id;  // RS_INTENT_SENSOR_*
            uint8_t id;         // RS_INTENT_BRANCH_*
        };

        // A control whose state the Intent binds; the others (e.g. illumination) pass through as the device lists them
        struct bound_control
        {
            uint8_t sensor_id;                  // RS_INTENT_SENSOR_*
            uint8_t kind;                       // RS_INTENT_CONTROL_SCALAR / COMPOSITE_DPP / HWMC
            uint16_t id;                        // RS_INTENT_CONTROL_*
            int option;                         // rs2_composite_option_id for a COMPOSITE_DPP control (its first
                                                // parameter is the state), else rs2_option
        };

        struct declaration;
        struct status;
    }

    // Global Intent over the depth XU: the Intent control and its status. The device's own Intent record is the
    // template for every write, so streams and controls the SDK does not know pass through as the device listed them.
    class d500_intent_device
        : public virtual d500_device
        , public intent_device_interface
    {
    public:
        // The device's streams and the controls its Intent binds
        d500_intent_device( std::shared_ptr< const d500_info > const & dev_info, std::vector< intent::branch > branches,
                            std::vector< intent::bound_control > controls );

        void set_intent( const std::string & json ) override;
        void validate_intent( const std::string & json ) override;
        void clear_intent() override;
        bool is_intent_set() override;
        bool is_streaming() override;
        std::string get_intent() override;
        void set_intent( const stream_profiles & profiles ) override;

        void intent_allows_or_throw( const stream_profiles & requests ) override;
        void throw_if_start_refused() override;

    private:
        std::vector< uint8_t > read_intent_control( uint8_t control );
        intent::status read_intent_status();
        std::vector< uint8_t > read_intent_records();
        std::string intent_unsupported_reason();
        void check_intent_supported();
        void throw_if_streaming( const char * what );
        void write_intent( uint8_t op, const std::vector< uint8_t > & records, const char * what,
                           const intent::declaration * decl = nullptr );
        std::string reject_reason( const intent::status & s, const intent::declaration * decl );
        std::string sensor_name( uint8_t sensor_id );
        void declare( const intent::declaration & decl, uint8_t op );
        void declare_json( const std::string & json, uint8_t op );
        intent::declaration parse_declaration( const std::string & json );
        sensor_interface * control_sensor( uint8_t sensor_id );
        bool current_state( const intent::bound_control & control, uint8_t & state );

        std::vector< intent::branch > const _branches;
        std::vector< intent::bound_control > const _bound_controls;
        std::mutex _intent_mutex;
        bool _intent_probed = false;
        std::string _intent_unsupported;
        std::vector< uint8_t > _own_intent;  // records read back after this application's SET; empty if none
    };
}
