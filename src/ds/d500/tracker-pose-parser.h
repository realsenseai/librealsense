// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/float3.h>
#include <include/librealsense2/h/rs_types.h>

#include <cstddef>
#include <cstdint>


namespace librealsense {
namespace pose_tracker {


// D585 tracker pose, HID input report ID 4 (little-endian), the firmware's TrackerPose protobuf message (FW design
// v0.26, section 5.4):
//   [0] report ID, [1] format version, [2..3] message length in bits 0-14 (bit 15: bytes 8-11 hold a CRC-32 of
//   the message), [4..7] sequence number (restarts per session), [8..11] CRC, [12..] message, then zero padding.
// ROS axes (body: x forward, y left, z up); pose and covariance in the world frame, velocities in the body frame.
constexpr uint8_t POSE_REPORT_ID = 4;
constexpr uint8_t POSE_FORMAT_VERSION = 1;
constexpr size_t POSE_HEADER_SIZE = 12;
constexpr uint16_t POSE_LENGTH_MASK = 0x7FFF;
constexpr uint16_t POSE_CRC_VALID = 0x8000;
constexpr size_t POSE_COVARIANCE_SIZE = 21;

// Values follow the firmware message; 0 is UNSPECIFIED. rs2_tracker_state and rs2_tracker_error have its values too.
enum class tracker_confidence : uint8_t { unspecified, none, low, medium, high, count };


// One decoded pose, already in librealsense camera axes (x right, y down, z forward)
struct tracker_pose
{
    uint32_t sequence = 0;
    uint64_t timestamp_us = 0;
    rs2_tracker_state state = RS2_TRACKER_STATE_UNSPECIFIED;
    tracker_confidence confidence = tracker_confidence::unspecified;
    rs2_tracker_error error = RS2_TRACKER_ERROR_NONE;
    bool covariance_valid = false;
    uint32_t reset_count = 0;
    float3 translation = { 0, 0, 0 };
    float4 rotation = { 0, 0, 0, 1 };  // x, y, z, w
    float3 velocity = { 0, 0, 0 };
    float3 angular_velocity = { 0, 0, 0 };
    float pose_covariance[POSE_COVARIANCE_SIZE] = {};  // [t, theta] 6x6 upper triangle, row by row
};


enum class parse_status
{
    ok,
    too_short,          // shorter than the header, or than header + message length
    bad_report_id,
    unknown_version,
    bad_crc,
    bad_message,        // malformed protobuf
};

const char * to_string( parse_status );


// Checks the header and CRC, decodes the message (unknown fields skipped, unknown enums mapped per the
// compatibility rules) and converts the ROS axes of the firmware into librealsense camera axes.
parse_status parse_pose_report( const uint8_t * data, size_t size, tracker_pose & out );

// Decodes only the protobuf message, in firmware (ROS) axes
bool decode_pose_message( const uint8_t * data, size_t size, tracker_pose & out );

// ROS (x forward, y left, z up) -> camera (x right, y down, z forward), applied to t, R, v, w and covariance
void ros_to_camera_axes( tracker_pose & pose );

// Maps the tracker confidence to rs2_pose::tracker_confidence (0 failed .. 3 high)
uint32_t to_rs2_confidence( tracker_confidence );


// Counts the poses the firmware dropped, from the sequence numbers of one session
class sequence_tracker
{
public:
    void reset() { _has_last = false; _dropped = 0; }
    // Returns how many reports were skipped before this one
    uint32_t update( uint32_t sequence );
    uint64_t dropped() const { return _dropped; }

private:
    bool _has_last = false;
    uint32_t _last = 0;
    uint64_t _dropped = 0;
};


}  // namespace pose_tracker
}  // namespace librealsense
