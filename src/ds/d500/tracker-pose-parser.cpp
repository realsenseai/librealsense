// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "tracker-pose-parser.h"

#include <rsutils/number/crc32.h>

#include <algorithm>
#include <cstring>
#include <iterator>


namespace librealsense {
namespace pose_tracker {


namespace {


enum wire_type : uint32_t { WT_VARINT = 0, WT_I64 = 1, WT_LEN = 2, WT_I32 = 5 };

// Field numbers of TrackerPose in tracker-pose.proto
enum pose_field : uint32_t
{
    F_TIMESTAMP_US = 1,
    F_STATE,
    F_CONFIDENCE,
    F_ERROR,
    F_COVARIANCE_VALID,
    F_RESET_COUNT,
    F_TRANSLATION,
    F_ROTATION,
    F_VELOCITY,
    F_ANGULAR_VELOCITY,
    F_POSE_COVARIANCE,
};


// Minimal protobuf wire reader over a bounded buffer; every read fails cleanly at the end
class wire_reader
{
public:
    wire_reader( const uint8_t * data, size_t size ) : _p( data ), _end( data + size ) {}

    bool at_end() const { return _p == _end; }

    bool varint( uint64_t & value )
    {
        value = 0;
        for( int shift = 0; shift < 64 && _p < _end; shift += 7 )
        {
            uint8_t const b = *_p++;
            value |= uint64_t( b & 0x7F ) << shift;
            if( ! ( b & 0x80 ) )
                return true;
        }
        return false;
    }

    bool fixed32( uint32_t & value )
    {
        if( _end - _p < 4 )
            return false;
        value = uint32_t( _p[0] ) | uint32_t( _p[1] ) << 8 | uint32_t( _p[2] ) << 16 | uint32_t( _p[3] ) << 24;
        _p += 4;
        return true;
    }

    bool float32( float & value )
    {
        uint32_t bits;
        if( ! fixed32( bits ) )
            return false;
        std::memcpy( &value, &bits, sizeof( value ) );
        return true;
    }

    // Returns the bytes of a length-delimited field
    bool bytes( wire_reader & sub )
    {
        uint64_t len;
        if( ! varint( len ) || len > uint64_t( _end - _p ) )
            return false;
        sub = wire_reader( _p, size_t( len ) );
        _p += len;
        return true;
    }

    bool tag( uint32_t & field, uint32_t & type )
    {
        uint64_t t;
        if( ! varint( t ) || ( t >> 3 ) == 0 || ( t >> 3 ) > 0x1FFFFFFF )
            return false;
        field = uint32_t( t >> 3 );
        type = uint32_t( t & 7 );
        return true;
    }

    bool skip( uint32_t type )
    {
        uint64_t v;
        wire_reader sub( nullptr, 0 );
        switch( type )
        {
        case WT_VARINT: return varint( v );
        case WT_I64: return advance( 8 );
        case WT_LEN: return bytes( sub );
        case WT_I32: return advance( 4 );
        default: return false;  // groups are not used by proto3
        }
    }

private:
    bool advance( size_t n )
    {
        if( size_t( _end - _p ) < n )
            return false;
        _p += n;
        return true;
    }

    const uint8_t * _p;
    const uint8_t * _end;
};


// Decodes a Vec3 or Quaternion sub-message: floats numbered 1..n
bool decode_floats( wire_reader & r, float * values, uint32_t n )
{
    uint32_t field, type;
    while( ! r.at_end() )
    {
        if( ! r.tag( field, type ) )
            return false;
        if( field <= n && type == WT_I32 )
        {
            if( ! r.float32( values[field - 1] ) )
                return false;
        }
        else if( ! r.skip( type ) )
            return false;
    }
    return true;
}


// Signed permutation M with cam = M * ros: x_cam = -y_ros, y_cam = -z_ros, z_cam = x_ros
float3 ros_to_cam( float3 const & v )
{
    return { -v.y, -v.z, v.x };
}

constexpr int M_ROW_SOURCE[3] = { 1, 2, 0 };
constexpr float M_ROW_SIGN[3] = { -1.f, -1.f, 1.f };


}  // namespace


const char * to_string( parse_status status )
{
    switch( status )
    {
    case parse_status::ok: return "ok";
    case parse_status::too_short: return "too short";
    case parse_status::bad_report_id: return "bad report ID";
    case parse_status::unknown_version: return "unknown format version";
    case parse_status::bad_crc: return "bad CRC";
    case parse_status::bad_message: return "bad message";
    }
    return "unknown";
}


bool decode_pose_message( const uint8_t * data, size_t size, tracker_pose & out )
{
    // Protobuf defaults: every field 0 when not sent, including the quaternion
    out.timestamp_us = 0;
    out.state = RS2_TRACKER_STATE_UNSPECIFIED;
    out.confidence = tracker_confidence::unspecified;
    out.error = RS2_TRACKER_ERROR_NONE;
    out.covariance_valid = false;
    out.reset_count = 0;
    out.translation = out.velocity = out.angular_velocity = { 0, 0, 0 };
    out.rotation = { 0, 0, 0, 0 };
    size_t n_covariance = 0;
    bool covariance_overflow = false;
    auto add_covariance = [&]( float value ) {
        if( n_covariance < POSE_COVARIANCE_SIZE )
            out.pose_covariance[n_covariance] = value;
        else
            covariance_overflow = true;
        ++n_covariance;
    };

    wire_reader r( data, size );
    uint32_t field, type;
    uint64_t v;
    while( ! r.at_end() )
    {
        if( ! r.tag( field, type ) )
            return false;
        bool ok = true;
        if( type == WT_VARINT && field >= F_TIMESTAMP_US && field <= F_RESET_COUNT )
        {
            if( ! r.varint( v ) )
                return false;
            int32_t const e = int32_t( uint32_t( v ) );  // enums are int32 on the wire
            switch( field )
            {
            case F_TIMESTAMP_US: out.timestamp_us = v; break;
            case F_STATE:
                out.state = e > 0 && e < RS2_TRACKER_STATE_COUNT ? rs2_tracker_state( e ) : RS2_TRACKER_STATE_UNSPECIFIED;
                break;
            case F_CONFIDENCE:
                out.confidence = e > 0 && e < int32_t( tracker_confidence::count ) ? tracker_confidence( e )
                                                                                    : tracker_confidence::unspecified;
                break;
            case F_ERROR:
                out.error = e >= 0 && e < RS2_TRACKER_ERROR_COUNT ? rs2_tracker_error( e ) : RS2_TRACKER_ERROR_OTHER;
                break;
            case F_COVARIANCE_VALID: out.covariance_valid = v != 0; break;
            case F_RESET_COUNT: out.reset_count = uint32_t( v ); break;
            }
        }
        else if( type == WT_LEN && field >= F_TRANSLATION && field <= F_ANGULAR_VELOCITY )
        {
            wire_reader sub( nullptr, 0 );
            if( ! r.bytes( sub ) )
                return false;
            switch( field )
            {
            case F_TRANSLATION: ok = decode_floats( sub, &out.translation.x, 3 ); break;
            case F_ROTATION: ok = decode_floats( sub, &out.rotation.x, 4 ); break;
            case F_VELOCITY: ok = decode_floats( sub, &out.velocity.x, 3 ); break;
            case F_ANGULAR_VELOCITY: ok = decode_floats( sub, &out.angular_velocity.x, 3 ); break;
            }
        }
        else if( field == F_POSE_COVARIANCE && type == WT_LEN )  // packed
        {
            wire_reader sub( nullptr, 0 );
            float f;
            if( ! r.bytes( sub ) )
                return false;
            while( ok && ! sub.at_end() )
            {
                ok = sub.float32( f );
                if( ok )
                    add_covariance( f );
            }
        }
        else if( field == F_POSE_COVARIANCE && type == WT_I32 )  // unpacked: parsers must accept both
        {
            float f;
            ok = r.float32( f );
            if( ok )
                add_covariance( f );
        }
        else
            ok = r.skip( type );  // unknown field, or a known number with a wire type we don't expect
        if( ! ok )
            return false;
    }

    // A covariance that is not the full upper triangle can't be used
    if( n_covariance != POSE_COVARIANCE_SIZE || covariance_overflow )
        out.covariance_valid = false;
    if( ! out.covariance_valid )
        std::fill( std::begin( out.pose_covariance ), std::end( out.pose_covariance ), 0.f );
    // A rotation not sent at all would be the zero quaternion; report identity instead
    if( out.rotation.x == 0 && out.rotation.y == 0 && out.rotation.z == 0 && out.rotation.w == 0 )
        out.rotation.w = 1;
    return true;
}


void ros_to_camera_axes( tracker_pose & pose )
{
    pose.translation = ros_to_cam( pose.translation );
    pose.velocity = ros_to_cam( pose.velocity );
    pose.angular_velocity = ros_to_cam( pose.angular_velocity );

    // R' = M R M^T: M is a proper rotation, so the quaternion axis turns by M and w is unchanged
    float3 const axis = ros_to_cam( { pose.rotation.x, pose.rotation.y, pose.rotation.z } );
    pose.rotation = { axis.x, axis.y, axis.z, pose.rotation.w };

    if( ! pose.covariance_valid )
        return;
    // C' = J C J^T with J = diag(M, M); M is a signed permutation, so C'(i,j) = s_i s_j C(p_i, p_j)
    float full[6][6];
    for( int i = 0, k = 0; i < 6; ++i )
        for( int j = i; j < 6; ++j, ++k )
            full[i][j] = full[j][i] = pose.pose_covariance[k];
    auto source = []( int i ) { return ( i / 3 ) * 3 + M_ROW_SOURCE[i % 3]; };
    auto sign = []( int i ) { return M_ROW_SIGN[i % 3]; };
    for( int i = 0, k = 0; i < 6; ++i )
        for( int j = i; j < 6; ++j, ++k )
            pose.pose_covariance[k] = sign( i ) * sign( j ) * full[source( i )][source( j )];
}


parse_status parse_pose_report( const uint8_t * data, size_t size, tracker_pose & out )
{
    if( ! data || size < POSE_HEADER_SIZE )
        return parse_status::too_short;
    if( data[0] != POSE_REPORT_ID )
        return parse_status::bad_report_id;
    if( data[1] != POSE_FORMAT_VERSION )
        return parse_status::unknown_version;

    uint16_t const length_field = uint16_t( data[2] | data[3] << 8 );
    size_t const length = length_field & POSE_LENGTH_MASK;
    if( size - POSE_HEADER_SIZE < length )
        return parse_status::too_short;

    const uint8_t * const message = data + POSE_HEADER_SIZE;
    if( length_field & POSE_CRC_VALID )
    {
        uint32_t const crc = uint32_t( data[8] ) | uint32_t( data[9] ) << 8 | uint32_t( data[10] ) << 16
                           | uint32_t( data[11] ) << 24;
        if( crc != rsutils::number::calc_crc32( message, length ) )
            return parse_status::bad_crc;
    }

    if( ! decode_pose_message( message, length, out ) )
        return parse_status::bad_message;
    out.sequence = uint32_t( data[4] ) | uint32_t( data[5] ) << 8 | uint32_t( data[6] ) << 16
                 | uint32_t( data[7] ) << 24;
    ros_to_camera_axes( out );
    return parse_status::ok;
}


uint32_t to_rs2_confidence( tracker_confidence confidence )
{
    switch( confidence )
    {
    case tracker_confidence::low: return 1;
    case tracker_confidence::medium: return 2;
    case tracker_confidence::high: return 3;
    default: return 0;  // NONE, UNSPECIFIED
    }
}


uint32_t sequence_tracker::update( uint32_t sequence )
{
    uint32_t gap = 0;
    uint32_t const diff = sequence - _last;  // wraps
    if( _has_last && diff != 0 && diff < 0x80000000u )
        gap = diff - 1;
    _has_last = true;
    _last = sequence;
    _dropped += gap;
    return gap;
}


}  // namespace pose_tracker
}  // namespace librealsense
