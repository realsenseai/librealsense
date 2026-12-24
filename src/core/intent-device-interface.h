// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "extension.h"
#include "stream-profile-interface.h"
#include "stream-profile.h"

#include <string>
#include <unordered_map>
#include <vector>

namespace librealsense {

// A device that takes a Global Intent: the streams and bound-control values it will be used with
class intent_device_interface
{
public:
    virtual ~intent_device_interface() = default;

    virtual void set_intent( const std::string & json ) = 0;
    virtual void validate_intent( const std::string & json ) = 0;
    virtual void clear_intent() = 0;
    virtual bool is_intent_set() = 0;
    virtual bool is_streaming() = 0;  // any stream of the device, by any application
    virtual std::string get_intent() = 0;

    // Declares these profiles, each from its wire format (RS2_FORMAT_ANY: the default), with bound controls at their
    // current values
    virtual void set_intent( const stream_profiles & profiles, const std::vector< rs2_format > & wire_formats ) = 0;

    // Throws if the Intent set on the device does not allow opening these profiles; else the declared wire format of
    // each request the Intent declares
    virtual std::unordered_map< stream_profile, rs2_format > declared_wire_formats_or_throw( const stream_profiles & requests ) = 0;

    // After a stream failed to start: throws the device's reason if it refused the start under the Intent
    virtual void throw_if_start_refused() = 0;
};

MAP_EXTENSION( RS2_EXTENSION_INTENT_DEVICE, intent_device_interface );

}  // namespace librealsense
