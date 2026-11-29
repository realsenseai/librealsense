// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "PointCloud2.h"
#include <fastcdr/Cdr.h>

using eprosima::fastcdr::Cdr;

namespace sensor_msgs {
namespace msg {

size_t PointField::getCdrSerializedSize( const PointField & data, size_t current_alignment )
{
    size_t const initial_alignment = current_alignment;
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 ) + data.name.size() + 1;  // name
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );                         // offset
    current_alignment += 1;                                                                  // datatype
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );                         // count
    return current_alignment - initial_alignment;
}

void PointField::serialize( Cdr & cdr ) const
{
    cdr << name.c_str() << offset << datatype << count;
}

void PointField::deserialize( Cdr & cdr )
{
    cdr >> name >> offset >> datatype >> count;
}

size_t PointCloud2::getCdrSerializedSize( const PointCloud2 & data, size_t current_alignment )
{
    size_t const initial_alignment = current_alignment;
    current_alignment += std_msgs::msg::Header::getCdrSerializedSize( data.header, current_alignment );
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );  // height
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );  // width
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );  // fields count
    for( auto & field : data.fields )
        current_alignment += PointField::getCdrSerializedSize( field, current_alignment );
    current_alignment += 1;                                           // is_bigendian
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );  // point_step
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 );  // row_step
    current_alignment += 4 + Cdr::alignment( current_alignment, 4 ) + data.data.size();
    current_alignment += 1;                                           // is_dense
    return current_alignment - initial_alignment;
}

void PointCloud2::serialize( Cdr & cdr ) const
{
    header.serialize( cdr );
    cdr << height << width << static_cast< uint32_t >( fields.size() );
    for( auto & field : fields )
        field.serialize( cdr );
    cdr << is_bigendian << point_step << row_step << data << is_dense;
}

void PointCloud2::deserialize( Cdr & cdr )
{
    header.deserialize( cdr );
    uint32_t n_fields = 0;
    cdr >> height >> width >> n_fields;
    fields.clear();
    for( uint32_t i = 0; i < n_fields; ++i )  // no up-front allocation: a bad count runs out of buffer instead
    {
        fields.emplace_back();
        fields.back().deserialize( cdr );
    }
    cdr >> is_bigendian >> point_step >> row_step >> data >> is_dense;
}

}  // namespace msg
}  // namespace sensor_msgs
