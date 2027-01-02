// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "d500-intent.h"
#include "d500-info.h"
#include "d500-private.h"

#include <src/color-sensor.h>
#include <src/sensor.h>
#include <src/stream.h>
#include <src/uvc-sensor.h>
#include <librealsense2/h/rs_dpp_header.h>
#include <src/intent/contract/rs_intent_tlv.h>

#include <rsutils/json.h>
#include <rsutils/string/from.h>
#include <rsutils/string/hexdump.h>
#include <rsutils/string/make-less-screamy.h>
#include <rsutils/type/fourcc.h>

#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace librealsense
{
namespace intent
{
    // Wire layout and IDs are RS_INTENT_* from the generated contract; records are type u8, flags u8, length u16, then
    // the value padded to 4 bytes
    const uint8_t STATE_DISABLED = 0;  // the STATE record of a stream that is not declared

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
        uint8_t sensor_id;  // RS_INTENT_SENSOR_*
        uint8_t kind;       // RS_INTENT_CONTROL_SCALAR / COMPOSITE_DPP / HWMC
        uint16_t id;        // RS_INTENT_CONTROL_*
        int option;         // rs2_composite_option_id for a COMPOSITE_DPP control (its first parameter is the state),
                            // else rs2_option
    };

    // Every D585 / D535 variant's branches and bound controls; the device's own Intent (the template) lists those it
    // has, and declare() refuses the others
    static const std::vector< branch > branches
        = { { RS2_STREAM_DEPTH, 0, RS_INTENT_SENSOR_STEREO, RS_INTENT_BRANCH_DEPTH },
            { RS2_STREAM_INFRARED, 1, RS_INTENT_SENSOR_STEREO, RS_INTENT_BRANCH_IR_LEFT },
            { RS2_STREAM_INFRARED, 2, RS_INTENT_SENSOR_STEREO, RS_INTENT_BRANCH_IR_RIGHT },
            { RS2_STREAM_COLOR, 1, RS_INTENT_SENSOR_STEREO, RS_INTENT_BRANCH_RGB_L },  // Dual RGB
            { RS2_STREAM_COLOR, 2, RS_INTENT_SENSOR_STEREO, RS_INTENT_BRANCH_RGB_R },
            { RS2_STREAM_COLOR, 0, RS_INTENT_SENSOR_COLOR, RS_INTENT_BRANCH_RGB },  // dedicated color sensor
            { RS2_STREAM_GYRO, 0, RS_INTENT_SENSOR_MOTION, RS_INTENT_BRANCH_GYRO },
            { RS2_STREAM_ACCEL, 0, RS_INTENT_SENSOR_MOTION, RS_INTENT_BRANCH_ACCEL },
            { RS2_STREAM_OBJECT_DETECTION, 0, RS_INTENT_SENSOR_PERCEPTION, RS_INTENT_BRANCH_OD },
            { RS2_STREAM_OCCUPANCY, 0, RS_INTENT_SENSOR_PERCEPTION, RS_INTENT_BRANCH_OCCUPANCY },
            { RS2_STREAM_LABELED_POINT_CLOUD, 0, RS_INTENT_SENSOR_PERCEPTION, RS_INTENT_BRANCH_LPCL },
            { RS2_STREAM_POINT_CLOUD, 0, RS_INTENT_SENSOR_PERCEPTION, RS_INTENT_BRANCH_PCL } };
    static const std::vector< bound_control > bound_controls = {
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_COMPOSITE_DPP, RS_INTENT_CONTROL_DECIMATION_FILTER_DPP,
          RS2_COMPOSITE_OPTION_DECIMATION_FILTER_DPP },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_COMPOSITE_DPP, RS_INTENT_CONTROL_TEMPORAL_FILTER_DPP,
          RS2_COMPOSITE_OPTION_TEMPORAL_FILTER_DPP },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_COMPOSITE_DPP, RS_INTENT_CONTROL_IMPROVED_CLOSE_RANGE,
          RS2_COMPOSITE_OPTION_ICR_CONTROL },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_SCALAR, RS_INTENT_CONTROL_ENABLE_ALIGNED_DEPTH, RS2_OPTION_ENABLE_ALIGNED_DEPTH },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_HWMC, RS_INTENT_CONTROL_EMITTER_ON_OFF, RS2_OPTION_EMITTER_ON_OFF },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_SCALAR, RS_INTENT_CONTROL_INTER_CAM_SYNC_MODE, RS2_OPTION_INTER_CAM_SYNC_MODE },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_SCALAR, RS_INTENT_CONTROL_PASSIVE_DEPTH_MODE, RS2_OPTION_PASSIVE_DEPTH_MODE },
        { RS_INTENT_SENSOR_STEREO, RS_INTENT_CONTROL_HWMC, RS_INTENT_CONTROL_DUAL_RGB_RECTIFICATION,
          RS2_OPTION_DUAL_RGB_RECTIFICATION },
        { RS_INTENT_SENSOR_COLOR, RS_INTENT_CONTROL_SCALAR, RS_INTENT_CONTROL_AE_PRIORITY, RS2_OPTION_AUTO_EXPOSURE_PRIORITY } };

    struct record
    {
        uint8_t type = 0;
        uint8_t flags = 0;
        std::vector< uint8_t > value;    // a leaf's payload
        std::vector< record > children;  // a container's records
    };

    struct status
    {
        uint8_t state = RS_INTENT_STATE_UNSET;
        uint8_t result = RS_INTENT_RESULT_OK;
        uint32_t active_mask = 0;  // the device's running streams, of every application
        std::string text;
        std::vector< std::array< uint8_t, RS_INTENT_REJECT_REASON_SIZE > > reasons;
        // What the device rejected; a refused start reports ADMISSION_REJECT as the result and its cause as the kind
        uint8_t kind = RS_INTENT_RESULT_OK, sensor = 0, branch = 0;
        uint16_t id = 0, detail = 0, skipped = 0;  // id: the rule of a CONSTRAINT, the control of a CONTROL_STATE, else 0
    };

    // A stream as the device serves it: its sensor and branch, and the native (wire) format, size and rate
    struct native_stream
    {
        uint8_t sensor_id = 0, branch_id = 0;  // branch 0: the SDK stream cannot be declared
        uint32_t format = 0, width = 0, height = 0, fps = 0;
        rs2_format wire = RS2_FORMAT_ANY;    // the SDK name of the native format
        rs2_format output = RS2_FORMAT_ANY;  // what the SDK converts it into; the device only stores it

        bool operator==( const native_stream & o ) const
        {
            return sensor_id == o.sensor_id && branch_id == o.branch_id && format == o.format && width == o.width
                && height == o.height && fps == o.fps;
        }
    };

    static std::string stream_name( rs2_stream stream, int index )
    {
        return rsutils::string::from() << rs2_stream_to_string( stream ) << ( index ? " " + std::to_string( index ) : "" );
    }

    // The SDK streams a branch serves, e.g. "Infrared 1 / Infrared 2"
    static std::string branch_name( uint8_t id )
    {
        std::string name;
        for( auto & b : branches )
            if( b.id == id )
                name += ( name.empty() ? "" : " / " ) + stream_name( b.stream, b.index );
        return name.empty() ? "branch " + std::to_string( id ) : name;
    }

    static std::string describe( const stream_profile & p )
    {
        return rsutils::string::from() << stream_name( p.stream, p.index ) << " " << rs2_format_to_string( p.format ) << " "
                                       << p.width << "x" << p.height << " @ " << p.fps;
    }

    // The FORMAT record carries the FourCC characters in order; rsutils::type::fourcc keeps the first one in the high byte
    static uint32_t reverse_bytes( uint32_t v )
    {
        return v >> 24 | ( v >> 8 & 0xFF00 ) | ( v & 0xFF00 ) << 8 | v << 24;
    }

    // The device takes its own UVC FourCC; the backends rename some (Y8 as GREY, or PAL8 on the mapping node;
    // YUY2 as YUYV on Linux; RW16 as BYR2 on Windows, or as BA10 / GR16). XYZC is the SDK's own GMSL XYZRGB tag
    static uint32_t uvc_fourcc( uint32_t f )
    {
        using rsutils::type::fourcc;
        static const std::map< uint32_t, uint32_t > aliases = { { fourcc( 'G', 'R', 'E', 'Y' ), fourcc( 'Y', '8', ' ', ' ' ) },
                                                                { fourcc( 'P', 'A', 'L', '8' ), fourcc( 'Y', '8', ' ', ' ' ) },
                                                                { fourcc( 'X', 'Y', 'Z', 'C' ), fourcc( 'Y', '8', ' ', ' ' ) },
                                                                { fourcc( 'Y', 'U', 'Y', 'V' ), fourcc( 'Y', 'U', 'Y', '2' ) },
                                                                { fourcc( 'B', 'Y', 'R', '2' ), fourcc( 'R', 'W', '1', '6' ) },
                                                                { fourcc( 'B', 'A', '1', '0' ), fourcc( 'R', 'W', '1', '6' ) },
                                                                { fourcc( 'G', 'R', '1', '6' ), fourcc( 'R', 'W', '1', '6' ) } };
        auto it = aliases.find( f );
        return it != aliases.end() ? it->second : f;
    }

    static bool is_composite( const bound_control & c )
    {
        return c.kind == RS_INTENT_CONTROL_COMPOSITE_DPP;
    }

    static const bound_control * find_bound( uint8_t sensor_id, uint16_t id, int kind = -1 )
    {
        for( auto & c : bound_controls )
            if( c.sensor_id == sensor_id && c.id == id && ( kind < 0 || c.kind == kind ) )
                return &c;
        return nullptr;
    }

    // A CONTROL record: kind u8, state u8, id u16
    static const bound_control * find_bound( uint8_t sensor_id, const record & control )
    {
        if( control.value.size() < 4 )
            return nullptr;
        return find_bound( sensor_id, uint16_t( control.value[2] | control.value[3] << 8 ), control.value[0] );
    }

    static std::string control_name( const bound_control & c )
    {
        return is_composite( c ) ? rs2_composite_option_id_to_string( rs2_composite_option_id( c.option ) )
                                 : rs2_option_to_string( rs2_option( c.option ) );
    }

    struct declaration
    {
        std::map< uint8_t, native_stream > streams;           // by branch id
        std::map< uint8_t, std::string > sources;             // by branch id: the entry, "Intent sensors[0].streams[1] Color RGB8 ..."
        std::map< const bound_control *, uint8_t > controls;   // declared states
    };

    static size_t aligned( size_t length )
    {
        return ( length + RS_INTENT_RECORD_ALIGNMENT - 1 ) & ~size_t( RS_INTENT_RECORD_ALIGNMENT - 1 );
    }

    static std::vector< record > parse_records( const uint8_t * data, size_t size )
    {
        std::vector< record > records;
        for( size_t pos = 0; pos + RS_INTENT_RECORD_HEADER_SIZE <= size; )
        {
            record r;
            r.type = data[pos + RS_INTENT_RECORD_TYPE_OFFSET];
            r.flags = data[pos + RS_INTENT_RECORD_FLAGS_OFFSET];
            size_t length = data[pos + RS_INTENT_RECORD_LENGTH_OFFSET] | data[pos + RS_INTENT_RECORD_LENGTH_OFFSET + 1] << 8;
            if( pos + RS_INTENT_RECORD_HEADER_SIZE + length > size )
                throw io_exception( "Intent record overruns its container" );
            auto value = data + pos + RS_INTENT_RECORD_HEADER_SIZE;
            if( r.flags & RS_INTENT_FLAG_CONTAINER )
                r.children = parse_records( value, length );
            else
                r.value.assign( value, value + length );
            records.push_back( std::move( r ) );
            pos += RS_INTENT_RECORD_HEADER_SIZE + aligned( length );
        }
        return records;
    }

    static void encode_records( const std::vector< record > & records, std::vector< uint8_t > & out )
    {
        for( auto & r : records )
        {
            std::vector< uint8_t > value = r.value;
            if( r.flags & RS_INTENT_FLAG_CONTAINER )
            {
                value.clear();
                encode_records( r.children, value );
            }
            out.insert( out.end(), { r.type, r.flags, uint8_t( value.size() ), uint8_t( value.size() >> 8 ) } );
            out.insert( out.end(), value.begin(), value.end() );
            out.resize( aligned( out.size() ), 0 );
        }
    }

    static record leaf( uint8_t type, uint32_t value, size_t size )
    {
        record r;
        r.type = type;
        for( size_t i = 0; i < size; ++i )
            r.value.push_back( uint8_t( value >> ( 8 * i ) ) );
        return r;
    }

    static uint32_t leaf_value( const record & r )
    {
        uint32_t value = 0;
        for( size_t i = 0; i < r.value.size() && i < 4; ++i )
            value |= uint32_t( r.value[i] ) << ( 8 * i );
        return value;
    }

    static const record * find_child( const record & r, uint8_t type )
    {
        for( auto & child : r.children )
            if( child.type == type )
                return &child;
        return nullptr;
    }

    static uint32_t child_value( const record & r, uint8_t type )
    {
        auto child = find_child( r, type );
        return child ? leaf_value( *child ) : 0;
    }

    static uint8_t sensor_id_of( const record & sensor )
    {
        auto id = find_child( sensor, RS_INTENT_RECORD_SENSOR_ID );
        return id ? uint8_t( leaf_value( *id ) ) : 0xFF;
    }

    static native_stream native_of( uint8_t sensor_id, const record & stream )
    {
        native_stream n;
        n.sensor_id = sensor_id;
        n.branch_id = uint8_t( child_value( stream, RS_INTENT_RECORD_BRANCH_ID ) );
        n.format = reverse_bytes( child_value( stream, RS_INTENT_RECORD_FORMAT ) );
        n.width = child_value( stream, RS_INTENT_RECORD_WIDTH );
        n.height = child_value( stream, RS_INTENT_RECORD_HEIGHT );
        n.fps = child_value( stream, RS_INTENT_RECORD_FPS );
        n.output = rs2_format( child_value( stream, RS_INTENT_RECORD_OUTPUT_FORMAT ) );
        return n;
    }

    // The declared (enabled) stream of a branch, or null if the branch is disabled or absent
    static const record * declared_stream( const std::vector< record > & records, uint8_t sensor_id, uint8_t branch_id )
    {
        for( auto & sensor : records )
            for( auto & r : sensor.children )
                if( sensor_id_of( sensor ) == sensor_id && r.type == RS_INTENT_RECORD_STREAM
                    && child_value( r, RS_INTENT_RECORD_BRANCH_ID ) == branch_id )
                    return find_child( r, RS_INTENT_RECORD_FORMAT ) ? &r : nullptr;
        return nullptr;
    }

    // The stream an SDK profile of this sensor is served by when converted from this wire format; by default from the one
    // opening it reads
    static native_stream native_of( synthetic_sensor & sensor, const std::shared_ptr< stream_profile_interface > & sp,
                                    rs2_format wire_format = RS2_FORMAT_ANY )
    {
        native_stream n;
        auto const p = to_profile( sp.get() );
        for( auto & b : branches )
            if( b.stream == p.stream && b.index == p.index )
                n = { b.sensor_id, b.id };
        n.output = p.format;
        if( n.branch_id == RS_INTENT_BRANCH_GYRO || n.branch_id == RS_INTENT_BRANCH_ACCEL )
        {
            n.format = rsutils::type::fourcc( 'M', 'X', 'Y', 'Z' );  // motion samples have no wire FourCC or size
            n.wire = sensor.get_wire_formats( *sp ).front();
            n.fps = p.fps;
        }
        else if( n.branch_id )
        {
            try
            {
                auto const sources = wire_format == RS2_FORMAT_ANY ? sensor.get_source_profiles( sp ) : sensor.get_source_candidates( sp );
                auto const it = std::find_if( sources.begin(), sources.end(), [&]( const std::shared_ptr< stream_profile_interface > & raw )
                                              { return wire_format == RS2_FORMAT_ANY || raw->get_format() == wire_format; } );
                if( it == sources.end() )
                    throw invalid_value_exception( std::string( "no raw profile in " ) + rs2_format_to_string( wire_format ) );
                auto & source = *it;
                auto & wire = dynamic_cast< backend_stream_profile & >( *source ).get_backend_profile();
                n.format = uvc_fourcc( wire.format );
                n.wire = source->get_format();
                n.width = wire.width;
                n.height = wire.height;
                // A shared USB carrier runs at twice the rate declared for each RGB producer.
                n.fps = ( n.branch_id == RS_INTENT_BRANCH_RGB_L || n.branch_id == RS_INTENT_BRANCH_RGB_R ) ? p.fps : wire.fps;
            }
            catch( std::exception const & e )
            {
                LOG_DEBUG( "Intent: no native stream for " << describe( p ) << ": " << e.what() );
                n.branch_id = 0;
            }
        }
        return n;
    }

    static status parse_status( const std::vector< uint8_t > & raw )
    {
        auto const u16 = [&]( size_t offset ) { return uint16_t( raw[offset] | raw[offset + 1] << 8 ); };
        status s;
        s.state = raw[RS_INTENT_STATUS_STATE_OFFSET];
        s.result = raw[RS_INTENT_STATUS_RESULT_OFFSET];
        std::memcpy( &s.active_mask, raw.data() + RS_INTENT_STATUS_ACTIVE_MASK_OFFSET, sizeof( s.active_mask ) );
        s.sensor = raw[RS_INTENT_STATUS_ERROR_SENSOR_OFFSET];
        s.branch = raw[RS_INTENT_STATUS_ERROR_BRANCH_OFFSET];
        s.id = u16( RS_INTENT_STATUS_ERROR_RULE_OFFSET );
        s.detail = u16( RS_INTENT_STATUS_ERROR_DETAIL_OFFSET );
        s.skipped = u16( RS_INTENT_STATUS_SKIPPED_COUNT_OFFSET );
        size_t text_len = std::min< size_t >( raw[RS_INTENT_STATUS_TEXT_LENGTH_OFFSET] | raw[RS_INTENT_STATUS_TEXT_LENGTH_OFFSET + 1] << 8,
                                              RS_INTENT_STATUS_TEXT_CAPACITY );
        s.text.assign( raw.begin() + RS_INTENT_STATUS_TEXT_OFFSET, raw.begin() + RS_INTENT_STATUS_TEXT_OFFSET + text_len );
        s.text = s.text.c_str();  // drop trailing NULs
        size_t count = std::min< size_t >( raw[RS_INTENT_STATUS_REASON_COUNT_OFFSET], RS_INTENT_MAX_REJECT_REASONS );
        for( size_t i = 0; i < count; ++i )
        {
            std::array< uint8_t, RS_INTENT_REJECT_REASON_SIZE > reason;
            std::copy_n( raw.begin() + RS_INTENT_STATUS_HEADER_SIZE + i * RS_INTENT_REJECT_REASON_SIZE, RS_INTENT_REJECT_REASON_SIZE,
                         reason.begin() );
            s.reasons.push_back( reason );
        }
        s.kind = s.reasons.empty() ? s.result : s.reasons.front()[RS_INTENT_REASON_KIND_OFFSET];
        return s;
    }

    static composite_option_interface * find_composite( sensor_interface & sensor, rs2_composite_option_id id )
    {
        if( sensor.supports_composite_option( id ) )
            return &sensor.get_composite_option( id );
        for( auto & filter : sensor.get_supported_embedded_filters() )
            if( filter->supports_composite_option( id ) )
                return &filter->get_composite_option( id );
        return nullptr;
    }

    // The first int32 parameter, after the DPP header
    static uint8_t composite_state( const composite_option_interface & option )
    {
        auto raw = option.get_raw();
        int32_t value = 0;
        if( raw.size() < sizeof( dpp_header ) + sizeof( value ) )
            throw io_exception( "composite option value is too short" );
        std::memcpy( &value, raw.data() + sizeof( dpp_header ), sizeof( value ) );
        return uint8_t( value );
    }

    static void check_keys( const rsutils::json & j, const std::set< std::string > & allowed, const std::string & path )
    {
        if( ! j.is_object() )
            throw invalid_value_exception( "Intent " + path + ": expected an object" );
        for( auto it = j.begin(); it != j.end(); ++it )
            if( ! allowed.count( it.key() ) )
                throw invalid_value_exception( "Intent " + path + ": unknown key '" + it.key() + "'" );
    }

    static const rsutils::json & field( const rsutils::json & j, const char * key, const std::string & path )
    {
        auto it = j.find( key );
        if( it == j.end() )
            throw invalid_value_exception( "Intent " + path + ": missing '" + key + "'" );
        return *it;
    }

    static uint32_t unsigned_field( const rsutils::json & j, const char * key, const std::string & path )
    {
        auto & v = field( j, key, path );
        if( ! v.is_number_unsigned() )
            throw invalid_value_exception( "Intent " + path + "." + key + ": expected a non-negative integer" );
        return v.get< uint32_t >();
    }

    // An optional array; empty if missing
    static const rsutils::json & array_field( const rsutils::json & j, const char * key, const std::string & path )
    {
        static const rsutils::json none = rsutils::json::array();
        auto it = j.find( key );
        if( it != j.end() && ! it->is_array() )
            throw invalid_value_exception( "Intent " + path + key + ": expected an array" );
        return it != j.end() ? *it : none;
    }

    template< class T >
    static T enum_field( const rsutils::json & j, const char * key, const std::string & path, int count,
                         const char * ( *to_string )( T ) )
    {
        auto & v = field( j, key, path );
        if( v.is_string() )
            for( int i = 0; i < count; ++i )
                if( v.get< std::string >() == to_string( T( i ) ) )
                    return T( i );
        throw invalid_value_exception( "Intent " + path + "." + key + ": unknown name " + v.dump() );
    }
}  // namespace intent

    using namespace intent;

    // The SDK profile of this sensor equal to p, or null
    static std::shared_ptr< stream_profile_interface > find_sdk_profile( sensor_interface & s, const stream_profile & p )
    {
        if( auto sensor = dynamic_cast< synthetic_sensor * >( &s ) )
            for( auto & sp : sensor->get_stream_profiles() )
                if( to_profile( sp.get() ) == p )
                    return sp;
        return nullptr;
    }

    // The sensor's wire formats of an SDK profile; none if the Intent cannot declare it
    static std::vector< rs2_format > declarable_wire_formats( synthetic_sensor & sensor, const std::shared_ptr< stream_profile_interface > & sp )
    {
        return native_of( sensor, sp ).branch_id ? sensor.get_wire_formats( *sp ) : std::vector< rs2_format >();
    }

    // The SDK profile of this device equal to p, with its sensor; null if it offers none
    static std::shared_ptr< stream_profile_interface > find_sdk_profile( device_interface & dev, const stream_profile & p,
                                                                         synthetic_sensor *& sensor )
    {
        for( size_t k = 0; k < dev.get_sensors_count(); ++k )
            if( auto sp = find_sdk_profile( dev.get_sensor( k ), p ) )
            {
                sensor = dynamic_cast< synthetic_sensor * >( &dev.get_sensor( k ) );
                return sp;
            }
        return nullptr;
    }

    // The SDK profile of this sensor a declared stream serves, completing the stream; false if it offers none. With no
    // output format (set by another tool), or one this sensor does not offer, the first profile the SDK converts the
    // stream into. The profile's size can differ from the native one (Object Detection has none).
    static bool find_profile( sensor_interface & s, native_stream & n, stream_profile & p )
    {
        auto const of_branch = [&]( const std::shared_ptr< stream_profile_interface > & sp )
        {
            return std::any_of( branches.begin(), branches.end(), [&]( const branch & b )
                                { return b.id == n.branch_id && b.stream == sp->get_stream_type() && b.index == sp->get_stream_index(); } );
        };
        auto const sensor = dynamic_cast< synthetic_sensor * >( &s );
        if( ! sensor )
            return false;
        for( auto const output : { n.output, RS2_FORMAT_ANY } )
            for( auto & sp : sensor->get_stream_profiles() )
                if( ( output == RS2_FORMAT_ANY || sp->get_format() == output ) && of_branch( sp ) )
                    for( auto wire : declarable_wire_formats( *sensor, sp ) )
                    {
                        auto const served = native_of( *sensor, sp, wire );
                        if( served == n )
                        {
                            n = served;
                            p = to_profile( sp.get() );
                            return true;
                        }
                    }
        return false;
    }

    d500_intent_device::d500_intent_device( std::shared_ptr< const d500_info > const & dev_info )
        : device( dev_info )
        , d500_device( dev_info )
    {
    }

    std::vector< uint8_t > d500_intent_device::read_intent_control( uint8_t control )
    {
        std::vector< uint8_t > raw( RS_INTENT_WIRE_SIZE, 0 );
        get_raw_depth_sensor()->invoke_powered( [&]( platform::uvc_device & dev )
        {
            if( ! dev.get_xu( ds::depth_xu, control, raw.data(), int( raw.size() ) ) )
                throw io_exception( rsutils::string::from() << "Failed to read Intent control " << int( control ) );
        } );
        return raw;
    }

    status d500_intent_device::read_intent_status()
    {
        return parse_status( read_intent_control( RS_INTENT_XU_STATUS ) );
    }

    // The TLV records of the stored Intent, or of the device's all-disabled template while none is set
    std::vector< uint8_t > d500_intent_device::read_intent_records()
    {
        auto raw = read_intent_control( RS_INTENT_XU_INTENT );
        size_t size = raw[RS_INTENT_ENVELOPE_TLV_SIZE_OFFSET] | raw[RS_INTENT_ENVELOPE_TLV_SIZE_OFFSET + 1] << 8;
        auto const major = raw[RS_INTENT_ENVELOPE_MAJOR_OFFSET];
        if( major != RS_INTENT_VERSION_MAJOR || size > RS_INTENT_MAX_TLV_SIZE )
            throw io_exception( rsutils::string::from() << "Unsupported Intent record: version " << int( major ) << ", size " << size );
        return std::vector< uint8_t >( raw.begin() + RS_INTENT_ENVELOPE_SIZE, raw.begin() + RS_INTENT_ENVELOPE_SIZE + size );
    }

    // Empty if the device serves the Intent; the answer is kept, as the firmware cannot change while connected
    std::string d500_intent_device::intent_unsupported_reason()
    {
        if( ! _intent_probed )
        {
            try
            {
                auto major = read_intent_control( RS_INTENT_XU_STATUS )[RS_INTENT_STATUS_MAJOR_OFFSET];
                if( major != RS_INTENT_VERSION_MAJOR )
                    _intent_unsupported = rsutils::string::from() << "Global Intent version " << int( major ) << " is not supported";
            }
            catch( std::exception const & e )
            {
                LOG_DEBUG( "Intent status not readable: " << e.what() );
                _intent_unsupported = rsutils::string::from() << "Global Intent is not supported by this camera's firmware (FW "
                                                              << _fw_version << ")";
            }
            _intent_probed = true;
        }
        return _intent_unsupported;
    }

    void d500_intent_device::check_intent_supported()
    {
        auto reason = intent_unsupported_reason();
        if( ! reason.empty() )
            throw not_implemented_exception( reason );
    }

    // The device takes an Intent only while all its streams are off; this checks this application's streams
    void d500_intent_device::throw_if_streaming( const char * what )
    {
        for( size_t i = 0; i < get_sensors_count(); ++i )
            if( get_sensor( i ).is_streaming() )
                throw wrong_api_call_sequence_exception( rsutils::string::from() << what << " requires all streams of the device to be stopped" );
    }

    void d500_intent_device::write_intent( uint8_t op, const std::vector< uint8_t > & records, const char * what,
                                           const declaration * decl )
    {
        if( records.size() > RS_INTENT_MAX_TLV_SIZE )
            throw invalid_value_exception( rsutils::string::from() << "Intent is " << records.size() << " bytes; the device takes "
                                                                   << RS_INTENT_MAX_TLV_SIZE );
        std::vector< uint8_t > data( RS_INTENT_ENVELOPE_SIZE, 0 );
        data[RS_INTENT_ENVELOPE_MAJOR_OFFSET] = RS_INTENT_VERSION_MAJOR;
        data[RS_INTENT_ENVELOPE_MINOR_OFFSET] = RS_INTENT_VERSION_MINOR;
        data[RS_INTENT_ENVELOPE_PATCH_OFFSET] = RS_INTENT_VERSION_PATCH;
        data[RS_INTENT_ENVELOPE_OPERATION_OFFSET] = op;
        data[RS_INTENT_ENVELOPE_TLV_SIZE_OFFSET] = uint8_t( records.size() );
        data[RS_INTENT_ENVELOPE_TLV_SIZE_OFFSET + 1] = uint8_t( records.size() >> 8 );
        data.insert( data.end(), records.begin(), records.end() );
        data.resize( RS_INTENT_WIRE_SIZE, 0 );

        // A rejected write either throws or returns false, depending on the backend; the status tells why
        bool written = false;
        std::string transfer_error;
        try
        {
            get_raw_depth_sensor()->invoke_powered( [&]( platform::uvc_device & dev )
                                                    { written = dev.set_xu( ds::depth_xu, RS_INTENT_XU_INTENT, data.data(), int( data.size() ) ); } );
        }
        catch( std::exception const & e )
        {
            transfer_error = e.what();
        }
        if( written )
            return;

        status s;
        try
        {
            s = read_intent_status();
        }
        catch( std::exception const & e )
        {
            throw io_exception( rsutils::string::from() << what << " failed: " << ( transfer_error.empty() ? e.what() : transfer_error ) );
        }
        LOG_DEBUG( what << ": result " << int( s.result ) << ", reasons "
                        << rsutils::string::hexdump( reinterpret_cast< const uint8_t * >( s.reasons.data() ),
                                                     s.reasons.size() * RS_INTENT_REJECT_REASON_SIZE ) );
        std::string const message = rsutils::string::from() << what << " rejected by the device: " << reject_reason( s, decl );
        if( s.result == RS_INTENT_RESULT_BUSY || s.result == RS_INTENT_RESULT_WRONG_STATE || s.result == RS_INTENT_RESULT_READ_ONLY )
            throw wrong_api_call_sequence_exception( message );
        if( s.result == RS_INTENT_RESULT_OK )
            throw io_exception( rsutils::string::from() << what << " failed: " << transfer_error );
        throw invalid_value_exception( message );
    }

    // A status detail by the contract's names: the mismatching fields of a STREAM_MISMATCH, the parse error of an
    // INVALID or INCOMPLETE; else its number
    static std::string detail_names( const status & s )
    {
        using rsutils::string::make_less_screamy;
        std::string names;
        if( s.kind == RS_INTENT_RESULT_STREAM_MISMATCH )
        {
#define BIT( X ) if( s.detail & RS_INTENT_MISMATCH_##X ) names += ( names.empty() ? "" : ", " ) + make_less_screamy( #X );
            BIT( UNDECLARED ) BIT( DISABLED ) BIT( FORMAT ) BIT( WIDTH ) BIT( HEIGHT ) BIT( FPS ) BIT( STALE )
#undef BIT
        }
        else if( s.kind == RS_INTENT_RESULT_INVALID || s.kind == RS_INTENT_RESULT_INCOMPLETE )
            switch( s.detail )
            {
#define CASE( X ) case RS_INTENT_PARSE_##X: names = make_less_screamy( #X ); break;
            CASE( TRANSFER_SIZE ) CASE( MAJOR ) CASE( OPERATION ) CASE( RESERVED ) CASE( TLV_SIZE ) CASE( BOUNDS ) CASE( SHAPE )
            CASE( MISPLACED ) CASE( UNKNOWN_CRITICAL ) CASE( UNSUPPORTED ) CASE( DUPLICATE ) CASE( VALUE ) CASE( CAPACITY ) CASE( MISSING )
#undef CASE
            }
        return names.empty() ? "detail " + std::to_string( s.detail ) : names;
    }

    static std::string result_name( uint8_t result )
    {
        switch( result )
        {
#define CASE( X ) case RS_INTENT_RESULT_##X: return rsutils::string::make_less_screamy( #X );
        CASE( BUSY ) CASE( INVALID ) CASE( INCOMPLETE ) CASE( CONSTRAINT ) CASE( WRONG_STATE ) CASE( STREAM_MISMATCH )
        CASE( CONTROL_STATE ) CASE( READ_ONLY ) CASE( ADMISSION_REJECT ) CASE( INTERNAL )
#undef CASE
        }
        return "result " + std::to_string( result );
    }

    // A Constraint Library rule's sentence; else the Status fields, naming what the ids refer to: the declared entry
    // ("Intent sensors[0].streams[1] Point Cloud XYZ32F ...: Constraint, device rule 10"), else the stream or control at
    // the end ("Control State (Emitter On Off)"), else the sensor
    std::string d500_intent_device::reject_reason( const status & s, const declaration * decl )
    {
        std::string name;
        if( s.branch )
            name = branch_name( s.branch );
        else if( s.kind == RS_INTENT_RESULT_CONTROL_STATE )
            if( auto c = find_bound( s.sensor, s.id ) )
                name = control_name( *c );
        rsutils::string::from reason;
        if( s.kind == RS_INTENT_RESULT_CONSTRAINT && s.id >= RS_INTENT_RULE_LIBRARY_BASE && ! s.text.empty() )
            reason << s.text;
        else
        {
            if( decl && decl->sources.count( s.branch ) )
            {
                reason << decl->sources.at( s.branch ) << ": ";
                name.clear();
            }
            else if( name.empty() && s.sensor )
                reason << sensor_name( s.sensor ) << ": ";
            reason << result_name( s.kind );
            if( s.kind == RS_INTENT_RESULT_CONSTRAINT )
                reason << ", device rule " << s.id;
            if( s.detail )
                reason << ", " << detail_names( s );
            if( s.skipped )
                reason << ", " << s.skipped << " records skipped";
        }
        if( ! name.empty() )
            reason << " (" << name << ")";
        return reason;
    }

    // The SDK sensor that serves an Intent sensor's streams, by its name
    std::string d500_intent_device::sensor_name( uint8_t sensor_id )
    {
        for( auto & b : branches )
            for( size_t i = 0; b.sensor_id == sensor_id && i < get_sensors_count(); ++i )
                for( auto & sp : get_sensor( i ).get_stream_profiles() )
                    if( sp->get_stream_type() == b.stream )
                        return get_sensor( i ).get_info( RS2_CAMERA_INFO_NAME );
        return "sensor " + std::to_string( sensor_id );
    }

    // The template keeps every record the SDK does not set; streams not declared are disabled
    void d500_intent_device::declare( const declaration & decl, uint8_t op )
    {
        char const * const what = op == RS_INTENT_OP_SET ? "Set Intent" : "Validate Intent";
        throw_if_streaming( what );
        auto const template_records = read_intent_records();
        auto records = parse_records( template_records.data(), template_records.size() );
        std::set< uint8_t > placed;
        std::set< const bound_control * > bound;
        for( auto & sensor : records )
        {
            auto const sensor_id = sensor_id_of( sensor );
            for( auto & r : sensor.children )
            {
                if( r.type == RS_INTENT_RECORD_STREAM )
                {
                    auto b = find_child( r, RS_INTENT_RECORD_BRANCH_ID );
                    if( ! b )
                        continue;
                    auto const branch_id = record( *b );
                    auto it = decl.streams.find( uint8_t( leaf_value( branch_id ) ) );
                    if( it == decl.streams.end() || it->second.sensor_id != sensor_id )
                    {
                        r.children = { branch_id, leaf( RS_INTENT_RECORD_STATE, STATE_DISABLED, 1 ) };
                        continue;
                    }
                    auto & n = it->second;
                    r.children = { branch_id, leaf( RS_INTENT_RECORD_FORMAT, reverse_bytes( n.format ), 4 ),
                                   leaf( RS_INTENT_RECORD_WIDTH, n.width, 2 ), leaf( RS_INTENT_RECORD_HEIGHT, n.height, 2 ),
                                   leaf( RS_INTENT_RECORD_FPS, n.fps, 2 ),
                                   leaf( RS_INTENT_RECORD_OUTPUT_FORMAT, n.output, 4 ) };
                    placed.insert( it->first );
                }
                else if( r.type == RS_INTENT_RECORD_CONTROL )
                {
                    auto c = find_bound( sensor_id, r );
                    if( ! c )
                        continue;
                    bound.insert( c );
                    uint8_t state = 0;
                    auto it = decl.controls.find( c );
                    if( it != decl.controls.end() )
                        r.value[1] = it->second;
                    else if( current_state( *c, state ) )
                        r.value[1] = state;
                }
            }
        }
        for( auto & s : decl.streams )
            if( ! placed.count( s.first ) )
                throw invalid_value_exception( rsutils::string::from() << "Intent: " << branch_name( s.first )
                                                                       << " is not a stream of this device's Intent" );
        for( auto & c : decl.controls )
            if( ! bound.count( c.first ) )
                throw invalid_value_exception( rsutils::string::from() << "Intent: " << control_name( *c.first )
                                                                       << " is not bound by this device's Intent" );

        std::vector< uint8_t > encoded;
        encode_records( records, encoded );
        write_intent( op, encoded, what, &decl );
        if( op == RS_INTENT_OP_SET )
            _own_intent = read_intent_records();
    }

    sensor_interface * d500_intent_device::control_sensor( uint8_t sensor_id )
    {
        if( sensor_id == RS_INTENT_SENSOR_STEREO )
            return &get_depth_sensor();
        if( sensor_id == RS_INTENT_SENSOR_COLOR )  // the dedicated color sensor
            for( size_t i = 0; i < get_sensors_count(); ++i )
                if( &get_sensor( i ) != &get_depth_sensor() && dynamic_cast< color_sensor * >( &get_sensor( i ) ) )
                    return &get_sensor( i );
        return nullptr;
    }

    // The state is the option value, or a composite option's first parameter; false if not readable now
    bool d500_intent_device::current_state( const bound_control & c, uint8_t & state )
    {
        auto sensor = control_sensor( c.sensor_id );
        if( ! sensor )
            return false;
        try
        {
            if( is_composite( c ) )
            {
                auto composite = find_composite( *sensor, rs2_composite_option_id( c.option ) );
                if( composite )
                    state = composite_state( *composite );
                return composite != nullptr;
            }
            if( ! sensor->supports_option( rs2_option( c.option ) ) )
                return false;
            state = uint8_t( sensor->get_option( rs2_option( c.option ) ).query() );
            return true;
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Intent: " << control_name( c ) << " not readable, its declared state is kept: " << e.what() );
            return false;
        }
    }

    static void parse_streams( declaration & decl, sensor_interface & sensor, const rsutils::json & j, const std::string & sensor_path )
    {
        auto & streams = array_field( j, "streams", sensor_path );
        std::set< std::string > listed;
        for( size_t i = 0; i < streams.size(); ++i )
        {
            auto & s = streams[i];
            std::string const path = rsutils::string::from() << sensor_path << "streams[" << i << "]";
            check_keys( s, { "stream", "index", "state", "output_format", "wire_format", "width", "height", "fps" }, path );
            stream_profile p;
            p.stream = enum_field( s, "stream", path, RS2_STREAM_COUNT, &rs2_stream_to_string );
            p.index = s.contains( "index" ) ? int( unsigned_field( s, "index", path ) ) : 0;
            auto const name = stream_name( p.stream, p.index );
            auto const profiles = sensor.get_stream_profiles();
            if( std::none_of( profiles.begin(), profiles.end(), [&]( const std::shared_ptr< stream_profile_interface > & sp )
                              { return sp->get_stream_type() == p.stream && sp->get_stream_index() == p.index; } ) )
                throw invalid_value_exception( "Intent " + path + ": " + name + " is not a stream of " + sensor.get_info( RS2_CAMERA_INFO_NAME ) );
            if( ! listed.insert( name ).second )
                throw invalid_value_exception( "Intent " + path + ": " + name + " is listed twice" );

            auto const state = s.find( "state" );
            if( state != s.end() && *state != "enabled" && *state != "disabled" )
                throw invalid_value_exception( "Intent " + path + ".state: expected \"enabled\" or \"disabled\", not " + state->dump() );
            if( state != s.end() && *state == "disabled" )
                continue;  // as a stream not listed

            p.format = enum_field( s, "output_format", path, RS2_FORMAT_COUNT, &rs2_format_to_string );
            p.width = unsigned_field( s, "width", path );
            p.height = unsigned_field( s, "height", path );
            p.fps = unsigned_field( s, "fps", path );
            auto const sp = find_sdk_profile( sensor, p );
            if( ! sp )
                throw invalid_value_exception( "Intent " + path + ": " + describe( p ) + " matches no profile of "
                                               + sensor.get_info( RS2_CAMERA_INFO_NAME ) );
            auto wire = RS2_FORMAT_ANY;
            if( s.contains( "wire_format" ) )
            {
                wire = enum_field( s, "wire_format", path, RS2_FORMAT_COUNT, &rs2_format_to_string );
                try
                {
                    requested_wire_formats( sensor, { sp }, { wire } );
                }
                catch( std::exception const & e )
                {
                    throw invalid_value_exception( "Intent " + path + ".wire_format: " + e.what() );
                }
            }
            auto const n = native_of( dynamic_cast< synthetic_sensor & >( sensor ), sp, wire );
            if( ! n.branch_id )
                throw invalid_value_exception( "Intent " + path + ": " + name + " cannot be declared" );
            decl.streams.emplace( n.branch_id, n );
            decl.sources.emplace( n.branch_id, "Intent " + path + " " + describe( p ) );
        }
    }

    void d500_intent_device::parse_controls( declaration & decl, sensor_interface & sensor, const rsutils::json & j,
                                             const std::string & sensor_path )
    {
        auto & controls = array_field( j, "controls", sensor_path );
        for( size_t i = 0; i < controls.size(); ++i )
        {
            auto & c = controls[i];
            std::string const path = rsutils::string::from() << sensor_path << "controls[" << i << "]";
            check_keys( c, { "option", "composite_option", "value" }, path );
            bool const composite = c.contains( "composite_option" );
            if( composite == c.contains( "option" ) )
                throw invalid_value_exception( "Intent " + path + ": expected one of 'option' or 'composite_option'" );
            int const option_id = composite ? int( enum_field( c, "composite_option", path, RS2_COMPOSITE_OPTION_COUNT,
                                                               &rs2_composite_option_id_to_string ) )
                                            : int( enum_field( c, "option", path, RS2_OPTION_COUNT, &rs2_option_to_string ) );
            const bound_control * bound = nullptr;
            for( auto & bc : bound_controls )
                if( is_composite( bc ) == composite && bc.option == option_id && control_sensor( bc.sensor_id ) == &sensor )
                    bound = &bc;
            if( ! bound )
                throw invalid_value_exception( "Intent " + path + ": not a control of " + sensor.get_info( RS2_CAMERA_INFO_NAME ) + " bound by the Intent" );

            auto & value = field( c, "value", path );
            uint8_t state = 0;
            if( composite )
            {
                if( ! value.is_number_unsigned() || value.get< uint32_t >() > 0xFF )
                    throw invalid_value_exception( "Intent " + path + ".value: expected the first parameter, an integer 0..255" );
                state = value.get< uint8_t >();
            }
            else
            {
                if( ! sensor.supports_option( rs2_option( option_id ) ) )
                    throw invalid_value_exception( "Intent " + path + ": " + control_name( *bound ) + " is not available on this device" );
                auto & opt = sensor.get_option( rs2_option( option_id ) );
                auto range = opt.get_range();
                float v = 0;
                bool found = value.is_boolean() || value.is_number();
                if( value.is_boolean() )
                    v = value.get< bool >() ? 1.f : 0.f;
                else if( value.is_number() )
                    v = value.get< float >();
                else if( value.is_string() )
                    for( auto x = range.min; ! found && range.step > 0 && x <= range.max; x += range.step )
                    {
                        auto desc = opt.get_value_description( x );
                        if( ( found = desc && value.get< std::string >() == desc ) )
                            v = x;
                    }
                else
                    throw invalid_value_exception( "Intent " + path + ".value: expected a boolean, number or value description" );
                if( ! found )
                    throw invalid_value_exception( "Intent " + path + ".value: no value of " + control_name( *bound ) + " is described as " + value.dump() );
                if( v < range.min || v > range.max || v != std::floor( v ) )
                    throw invalid_value_exception( rsutils::string::from() << "Intent " << path << ".value: " << v << " is not a value of "
                                                                           << control_name( *bound ) << " [" << range.min << ".." << range.max << "]" );
                state = uint8_t( v );
            }
            if( ! decl.controls.emplace( bound, state ).second )
                throw invalid_value_exception( "Intent " + path + ": " + control_name( *bound ) + " is declared twice" );
        }
    }

    declaration d500_intent_device::parse_declaration( const std::string & text )
    {
        auto const j = rsutils::json::parse( text, nullptr, false );
        if( j.is_discarded() )
            throw invalid_value_exception( "Intent is not valid JSON" );
        check_keys( j, { "sensors" }, "root" );
        auto & sensors = array_field( j, "sensors", "" );
        declaration decl;
        std::set< sensor_interface * > listed;
        for( size_t i = 0; i < sensors.size(); ++i )
        {
            std::string const path = rsutils::string::from() << "sensors[" << i << "]";
            check_keys( sensors[i], { "sensor", "streams", "controls" }, path );
            auto & name = field( sensors[i], "sensor", path );
            sensor_interface * sensor = nullptr;
            for( size_t k = 0; k < get_sensors_count() && ! sensor; ++k )
                if( name == get_sensor( k ).get_info( RS2_CAMERA_INFO_NAME ) )
                    sensor = &get_sensor( k );
            if( ! sensor )
                throw invalid_value_exception( "Intent " + path + ".sensor: unknown sensor " + name.dump() );
            if( ! listed.insert( sensor ).second )
                throw invalid_value_exception( "Intent " + path + ": " + name.dump() + " is listed twice" );
            parse_streams( decl, *sensor, sensors[i], path + "." );
            parse_controls( decl, *sensor, sensors[i], path + "." );
        }
        return decl;
    }

    void d500_intent_device::declare_json( const std::string & json, uint8_t op )
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        declare( parse_declaration( json ), op );
    }

    void d500_intent_device::set_intent( const std::string & json )
    {
        declare_json( json, RS_INTENT_OP_SET );
    }

    void d500_intent_device::validate_intent( const std::string & json )
    {
        declare_json( json, RS_INTENT_OP_VALIDATE_ONLY );
    }

    void d500_intent_device::set_intent( const stream_profiles & profiles, const std::vector< rs2_format > & wire_formats )
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        declaration decl;
        for( size_t i = 0; i < profiles.size(); ++i )
        {
            auto const p = to_profile( profiles[i].get() );
            synthetic_sensor * sensor = nullptr;
            auto const found = find_sdk_profile( *this, p, sensor );
            auto const n = found ? native_of( *sensor, found, wire_formats.at( i ) ) : native_stream();
            if( ! n.branch_id )
                throw invalid_value_exception( "Intent: " + describe( p ) + " cannot be declared" );
            decl.streams.emplace( n.branch_id, n );
            decl.sources.emplace( n.branch_id, "Intent " + describe( p ) );
        }
        declare( decl, RS_INTENT_OP_SET );
    }

    void d500_intent_device::clear_intent()
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        throw_if_streaming( "Clear Intent" );
        write_intent( RS_INTENT_OP_CLEAR, {}, "Clear Intent" );
        _own_intent.clear();
    }

    bool d500_intent_device::is_intent_set()
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        return read_intent_status().state != RS_INTENT_STATE_UNSET;
    }

    bool d500_intent_device::is_streaming()
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        return read_intent_status().active_mask != 0;
    }

    std::string d500_intent_device::get_intent()
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        check_intent_supported();
        bool const is_set = read_intent_status().state != RS_INTENT_STATE_UNSET;
        auto const bytes = read_intent_records();
        auto records = parse_records( bytes.data(), bytes.size() );
        auto sensors = rsutils::json::array();
        for( size_t k = 0; k < get_sensors_count(); ++k )
        {
            auto & sensor = get_sensor( k );
            auto streams = rsutils::json::array();
            auto controls = rsutils::json::array();
            for( auto & group : records )
                for( auto & r : group.children )
                {
                    auto const sensor_id = sensor_id_of( group );
                    auto n = native_of( sensor_id, r );
                    stream_profile p;
                    if( is_set && r.type == RS_INTENT_RECORD_STREAM && find_child( r, RS_INTENT_RECORD_FORMAT ) && find_profile( sensor, n, p ) )
                        streams.push_back( { { "stream", rs2_stream_to_string( p.stream ) }, { "index", p.index },
                                             { "output_format", rs2_format_to_string( p.format ) },
                                             { "wire_format", rs2_format_to_string( n.wire ) }, { "width", p.width },
                                             { "height", p.height }, { "fps", p.fps } } );
                    auto const c = r.type == RS_INTENT_RECORD_CONTROL ? find_bound( sensor_id, r ) : nullptr;
                    uint8_t state = c ? r.value[1] : 0;
                    if( ! c || control_sensor( c->sensor_id ) != &sensor
                        || ( ! is_composite( *c ) && ! sensor.supports_option( rs2_option( c->option ) ) )
                        || ( ! is_set && ! current_state( *c, state ) ) )
                        continue;
                    controls.push_back( { { is_composite( *c ) ? "composite_option" : "option", control_name( *c ) }, { "value", state } } );
                }
            if( ! streams.empty() || ! controls.empty() )
                sensors.push_back( { { "sensor", sensor.get_info( RS2_CAMERA_INFO_NAME ) }, { "streams", streams }, { "controls", controls } } );
        }
        return rsutils::json( { { "sensors", sensors } } ).dump( 4 );
    }

    // The device sees one stream for Infrared 1 and 2, so only the SDK can refuse an undeclared eye; and a request with
    // several wire formats must read the declared one. Also tells this application another one replaced its Intent.
    std::unordered_map< stream_profile, rs2_format > d500_intent_device::declared_wire_formats_or_throw( const stream_profiles & requests )
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        std::unordered_map< stream_profile, rs2_format > sources;
        struct request
        {
            synthetic_sensor * sensor = nullptr;
            std::shared_ptr< stream_profile_interface > sp;  // the SDK profile requested, of sensor
            std::vector< rs2_format > wires;                 // empty if the Intent cannot declare it
        };
        std::vector< request > resolved;
        bool check = false;
        for( auto & r : requests )
        {
            request q;
            q.sp = find_sdk_profile( *this, to_profile( r.get() ), q.sensor );
            if( q.sp )
                q.wires = declarable_wire_formats( *q.sensor, q.sp );
            check |= r->get_stream_type() == RS2_STREAM_INFRARED || q.wires.size() > 1;
            resolved.push_back( q );
        }
        if( ( _own_intent.empty() && ! check ) || ! intent_unsupported_reason().empty() )
            return sources;
        status s;
        std::vector< uint8_t > bytes;
        try
        {
            s = read_intent_status();
            if( s.state != RS_INTENT_STATE_UNSET )
                bytes = read_intent_records();
        }
        catch( std::exception const & e )
        {
            if( ! _own_intent.empty() )
                throw;
            LOG_INFO( "Intent: status failed before stream start, the device checks the Intent: " << e.what() );
            return sources;
        }
        if( s.state == RS_INTENT_STATE_UNSET )
        {
            if( _own_intent.empty() )
                return sources;
            _own_intent.clear();
            throw wrong_api_call_sequence_exception( "The Intent this application set was cleared by another application" );
        }
        if( ! _own_intent.empty() && bytes != _own_intent )
        {
            _own_intent.clear();
            throw wrong_api_call_sequence_exception( "The Intent this application set was replaced by another application" );
        }
        auto records = parse_records( bytes.data(), bytes.size() );
        for( auto & q : resolved )
        {
            if( q.wires.empty() )
                continue;
            auto const p = to_profile( q.sp.get() );
            auto const n = native_of( *q.sensor, q.sp );
            auto const declared = declared_stream( records, n.sensor_id, n.branch_id );
            if( p.stream == RS2_STREAM_INFRARED && ! declared )
                throw invalid_value_exception( stream_name( p.stream, p.index ) + " is not declared in the Intent" );
            for( auto wire : q.wires )
                if( declared && native_of( *q.sensor, q.sp, wire ).format == reverse_bytes( child_value( *declared, RS_INTENT_RECORD_FORMAT ) ) )
                {
                    sources[p] = wire;
                    break;
                }
        }
        return sources;
    }

    void d500_intent_device::throw_if_start_refused()
    {
        std::lock_guard< std::mutex > lock( _intent_mutex );
        status s;
        try
        {
            if( ! intent_unsupported_reason().empty() )
                return;
            s = read_intent_status();
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "Intent: no status after the failed start: " << e.what() );
            return;
        }
        if( s.result == RS_INTENT_RESULT_ADMISSION_REJECT )
            throw invalid_value_exception( "Stream start refused by the device: " + reject_reason( s, nullptr ) );
    }
}
