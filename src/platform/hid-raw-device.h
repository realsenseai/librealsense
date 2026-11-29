// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "uvc-device-info.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>


namespace librealsense {
namespace platform {


// Raw access to a vendor-defined top-level HID collection (not the HID sensor hub): feature reports and input reports
// as bytes. Report buffers include the report ID byte.
class hid_raw_device
{
public:
    using report_callback = std::function< void( const uint8_t * data, size_t size ) >;

    virtual ~hid_raw_device() = default;

    virtual void open() = 0;  // also drops input reports that are already queued
    virtual void close() = 0;
    virtual bool is_open() const = 0;

    // Returns false when the device refuses the report (an EP0 stall); throws on other errors
    virtual bool set_feature_report( const std::vector< uint8_t > & report ) = 0;
    virtual std::vector< uint8_t > get_feature_report( uint8_t report_id, size_t size ) = 0;

    // Calls the callback on a thread of its own for each input report, until stop_reading()
    virtual void start_reading( report_callback callback ) = 0;
    virtual void stop_reading() = 0;

    virtual std::string get_path() const = 0;
};


// The collection with this usage page on the same USB device as `interface`, or null when there is none or this
// backend does not support it
std::shared_ptr< hid_raw_device > create_hid_raw_device( const uvc_device_info & interface, uint16_t usage_page );


}  // namespace platform
}  // namespace librealsense
