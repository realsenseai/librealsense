// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// sensor_msgs/msg/PointField and sensor_msgs/msg/PointCloud2, for standalone CDR serialization

#pragma once

#include <std_msgs/msg/Header.h>

#include <stdint.h>
#include <string>
#include <vector>

namespace eprosima {
namespace fastcdr {
class Cdr;
}  // namespace fastcdr
}  // namespace eprosima

namespace sensor_msgs {
namespace msg {

struct PointField
{
    enum : uint8_t { INT8 = 1, UINT8, INT16, UINT16, INT32, UINT32, FLOAT32, FLOAT64 };

    std::string name;
    uint32_t offset = 0;
    uint8_t datatype = 0;
    uint32_t count = 0;

    static size_t getCdrSerializedSize( const PointField & data, size_t current_alignment = 0 );
    void serialize( eprosima::fastcdr::Cdr & cdr ) const;
    void deserialize( eprosima::fastcdr::Cdr & cdr );
};

struct PointCloud2
{
    std_msgs::msg::Header header;
    uint32_t height = 0;
    uint32_t width = 0;
    std::vector< PointField > fields;
    bool is_bigendian = false;
    uint32_t point_step = 0;
    uint32_t row_step = 0;
    std::vector< uint8_t > data;
    bool is_dense = false;

    static size_t getCdrSerializedSize( const PointCloud2 & data, size_t current_alignment = 0 );
    void serialize( eprosima::fastcdr::Cdr & cdr ) const;
    void deserialize( eprosima::fastcdr::Cdr & cdr );
};

}  // namespace msg
}  // namespace sensor_msgs
