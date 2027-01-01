// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
// Shared definitions between ros_file_format.h and ros2_file_format.h.
// Fold into ros2_file_format.h once ROS1 .bag support is removed.

#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <typeinfo>
#include "librealsense2/rs.h"
#include "sensor_msgs/image_encodings.h"
#include "core/pp-block-factory.h"
#include "core/processing-block-interface.h"
#include "core/serialization.h"
#include "core/video.h"
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/json.h>


enum ros_file_versions
{
    ROS_FILE_VERSION_2 = 2u,
    ROS_FILE_VERSION_3 = 3u,
    ROS_FILE_WITH_RECOMMENDED_PROCESSING_BLOCKS = 4u
};


namespace librealsense
{
    struct stream_descriptor
    {
        stream_descriptor() : type( RS2_STREAM_ANY ), index( 0 ) {}
        stream_descriptor( rs2_stream type, int index = 0 ) : type( type ), index( index ) {}

        rs2_stream type;
        int index;
    };

    inline void convert(rs2_format source, std::string& target)
    {
        switch (source)
        {
        case RS2_FORMAT_Z16: target = sensor_msgs::image_encodings::MONO16;     break;
        case RS2_FORMAT_RGB8: target = sensor_msgs::image_encodings::RGB8;      break;
        case RS2_FORMAT_BGR8: target = sensor_msgs::image_encodings::BGR8;      break;
        case RS2_FORMAT_RGBA8: target = sensor_msgs::image_encodings::RGBA8;    break;
        case RS2_FORMAT_BGRA8: target = sensor_msgs::image_encodings::BGRA8;    break;
        case RS2_FORMAT_Y8: target = sensor_msgs::image_encodings::TYPE_8UC1;   break;
        case RS2_FORMAT_Y16: target = sensor_msgs::image_encodings::TYPE_16UC1; break;
        case RS2_FORMAT_RAW8: target = sensor_msgs::image_encodings::MONO8;     break;
        case RS2_FORMAT_UYVY: target = sensor_msgs::image_encodings::YUV422;    break;
        default: target = rs2_format_to_string(source);
        }
    }

    template <typename T>
    inline bool convert(const std::string& source, T& target)
    {
        if (!try_parse(source, target))
        {
            LOG_INFO("Failed to convert source: " << source << " to matching " << typeid(T).name());
            return false;
        }
        return true;
    }

    // Specialized methods for selected types
    template <>
    inline bool convert(const std::string& source, rs2_format& target)
    {
        bool ret = true;
        std::string source_alias("");
        bool mapped_format = false;
        if (source == sensor_msgs::image_encodings::MONO16) {
            target = RS2_FORMAT_Z16;
            mapped_format = true;
        }
        else if (source == sensor_msgs::image_encodings::TYPE_8UC1) {
            target = RS2_FORMAT_Y8;
            mapped_format = true;
        }
        else if (source == sensor_msgs::image_encodings::TYPE_16UC1) {
            target = RS2_FORMAT_Y16;
            mapped_format = true;
        }
        else if (source == sensor_msgs::image_encodings::MONO8) {
            target = RS2_FORMAT_RAW8;
            mapped_format = true;
        }
        else if (source == sensor_msgs::image_encodings::YUV422) {
            target = RS2_FORMAT_UYVY;
            mapped_format = true;
        }
        else if (source == sensor_msgs::image_encodings::RGB8)       target = RS2_FORMAT_RGB8;
        else if (source == sensor_msgs::image_encodings::BGR8)       target = RS2_FORMAT_BGR8;
        else if (source == sensor_msgs::image_encodings::RGBA8)      target = RS2_FORMAT_RGBA8;
        else if (source == sensor_msgs::image_encodings::BGRA8)      target = RS2_FORMAT_BGRA8;

        // formats that need to be mapped to sdk native formats (e.g. MONO16)
        if (mapped_format)
            source_alias = std::string(rs2_format_to_string(target));
        else {
            // formats that are same as the sdk native formats (e.g.rgb8),
            // these need to be changed to upper case
            // because values in sensor_msgs::image_encodings are lower case
            source_alias = source;
            std::transform(source_alias.begin(), source_alias.end(), source_alias.begin(), ::toupper);
        }

        if (!(ret = try_parse(source_alias, target)))
        {
            LOG_ERROR("Failed to convert source: " << source << " to matching rs2_format");
        }
        return ret;
    }

    template <>
    inline bool convert(const std::string& source, double& target)
    {
        target = std::stod(source);
        return std::isfinite(target);
    }

    template <>
    inline bool convert(const std::string& source, long long& target)
    {
        target = std::stoll(source);
        return true;
    }

    // Device point cloud as an organized sensor_msgs/PointCloud2 (ROS1 message; the ROS2 writer copies it) carrying the payload as-is:
    // float32 x, y, z, and for XYZRGB the packed rgb float of ROS (bytes b, g, r, a)
    template< class point_cloud2 >
    void to_point_cloud2( frame_interface * frame, bool big_endian, point_cloud2 & cloud )
    {
        std::vector< std::string > names = { "x", "y", "z" };
        if( frame->get_stream()->get_format() == RS2_FORMAT_XYZRGB32F )
            names.push_back( "rgb" );
        for( auto & name : names )
        {
            typename decltype( cloud.fields )::value_type field;
            field.name = name;
            field.offset = static_cast< uint32_t >( 4 * cloud.fields.size() );
            field.datatype = field.FLOAT32;
            field.count = 1;
            cloud.fields.push_back( field );
        }
        cloud.is_bigendian = big_endian;
        cloud.point_step = static_cast< uint32_t >( 4 * cloud.fields.size() );
        auto data = frame->get_frame_data();
        cloud.data.assign( data, data + frame->get_frame_data_size() );
        // One row when the size is unknown (e.g. a .bag frame being converted, recorded before PointCloud2)
        auto profile = As< video_stream_profile_interface >( frame->get_stream() );
        bool const organized
            = profile && size_t( profile->get_width() ) * profile->get_height() * cloud.point_step == cloud.data.size();
        cloud.width = organized ? profile->get_width() : static_cast< uint32_t >( cloud.data.size() / cloud.point_step );
        cloud.height = organized ? profile->get_height() : 1;
        cloud.row_step = cloud.width * cloud.point_step;
    }

    constexpr const char* FRAME_NUMBER_MD_STR = "Frame number";
    constexpr const char* TIMESTAMP_DOMAIN_MD_STR = "timestamp_domain";
    constexpr const char* SYSTEM_TIME_MD_STR = "system_time";
    constexpr const char* MAPPER_CONFIDENCE_MD_STR = "Mapper Confidence";
    // Pose covariance (D585): "<valid> <21 floats>", full precision; absent for poses without covariance
    constexpr const char* POSE_COVARIANCE_MD_STR = "Pose Covariance";
    constexpr const char* FRAME_TIMESTAMP_MD_STR = "frame_timestamp";
    constexpr const char* TRACKER_CONFIDENCE_MD_STR = "Tracker Confidence";
    constexpr const char* TIMESTAMP_MD_STR = "timestamp";
    constexpr const char* DEPTH_UNITS_MD_STR = "depth_units";

    /**
    * Incremental number of the RealSense file format version
    * Since we maintain backward compatibility, changes to topics/messages are reflected by the version
    */
    constexpr uint32_t get_file_version()
    {
        return ROS_FILE_WITH_RECOMMENDED_PROCESSING_BLOCKS;
    }

    constexpr uint32_t get_minimum_supported_file_version()
    {
        return ROS_FILE_VERSION_2;
    }

    constexpr uint32_t get_device_index()
    {
        return 0; //TODO: change once SDK file supports multiple devices
    }

    constexpr device_serializer::nanoseconds get_static_file_info_timestamp()
    {
        return device_serializer::nanoseconds::min();
    }

    // The settings of the blocks that have any (see pp_block_with_settings), as a JSON object by block name; empty if none does
    inline std::string get_recorded_pp_settings( processing_blocks const & blocks )
    {
        auto recorded = rsutils::json::object();
        for( auto & block : blocks )
        {
            auto with_settings = std::dynamic_pointer_cast< pp_block_with_settings >( block );
            if( ! with_settings )
                continue;
            auto const & name = block->get_info( RS2_CAMERA_INFO_NAME );
            try
            {
                auto settings = with_settings->get_settings();
                if( ! settings.is_null() )
                    recorded[name] = std::move( settings );
            }
            catch( std::exception const & e )
            {
                LOG_WARNING( "Failed to get the settings of '" << name << "' to record: " << e.what() );
            }
        }
        return recorded.empty() ? std::string() : recorded.dump();
    }

    // The settings of one block out of the above; null if it has none
    inline rsutils::json find_recorded_pp_settings( std::string const & recorded, std::string const & block_name )
    {
        if( recorded.empty() )
            return {};
        try
        {
            auto settings = rsutils::json::parse( recorded );
            auto it = settings.find( block_name );
            if( it != settings.end() )
                return *it;
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Failed to read the recorded settings of '" << block_name << "': " << e.what() );
        }
        return {};
    }
}
