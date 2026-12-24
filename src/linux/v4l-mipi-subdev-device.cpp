// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "v4l-mipi-subdev-device.h"
#include "v4l-mipi-logic.h"

#include <src/librealsense-exception.h>
#include <rsutils/string/from.h>
#include <rsutils/type/fourcc.h>

#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <linux/v4l2-subdev.h>

namespace librealsense
{
    namespace platform
    {
        static constexpr uint32_t SUBDEV_SOURCE_PAD = 0;

        // Depth travels as UYVY on the bus
        static const rsutils::type::fourcc DEPTH_FORMAT( 'Z', '1', '6', ' ' );
        static const rsutils::type::fourcc DEPTH_BUS_FORMAT( 'U', 'Y', 'V', 'Y' );

        static uint32_t mbus_code_to_fourcc( uint32_t mbus_code )
        {
            switch( mbus_code )
            {
            case MEDIA_BUS_FMT_YUYV8_1X16: return V4L2_PIX_FMT_YUYV;
            case MEDIA_BUS_FMT_UYVY8_1X16: return V4L2_PIX_FMT_UYVY;
            case MEDIA_BUS_FMT_Y8_1X8:     return V4L2_PIX_FMT_GREY;
            default:                       return 0;
            }
        }

        // Only the active pad format can stream, so it is the only format and resolution exposed
        std::vector<stream_profile> v4l_mipi_subdev_device::get_profiles() const
        {
            v4l2_subdev_format fmt = {};
            fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
            fmt.pad = SUBDEV_SOURCE_PAD;
            if( xioctl( _sub_fd, VIDIOC_SUBDEV_G_FMT, &fmt ) < 0 )
                throw linux_backend_exception( rsutils::string::from() << "xioctl(VIDIOC_SUBDEV_G_FMT) failed on "
                                                                       << _info.subdev_path << ", errno=" << errno );

            uint32_t pixel_format = mbus_code_to_fourcc( fmt.format.code );
            if( ! pixel_format )
            {
                LOG_WARNING( "Unsupported media bus code 0x" << std::hex << fmt.format.code << std::dec << " on "
                                                             << _info.subdev_path );
                return {};
            }
            uint32_t fourcc = (const big_endian<int> &)pixel_format;
            if( fourcc == DEPTH_BUS_FORMAT && v4l_mipi_logic::is_device_depth_node( _name ) )
                fourcc = DEPTH_FORMAT;

            std::vector<stream_profile> results;
            v4l2_subdev_frame_interval_enum interval = {};
            interval.which = V4L2_SUBDEV_FORMAT_ACTIVE;
            interval.pad = SUBDEV_SOURCE_PAD;
            interval.code = fmt.format.code;
            interval.width = fmt.format.width;
            interval.height = fmt.format.height;
            for( ; ioctl( _sub_fd, VIDIOC_SUBDEV_ENUM_FRAME_INTERVAL, &interval ) == 0; ++interval.index )
            {
                if( interval.interval.numerator )
                    results.push_back( { fmt.format.width, fmt.format.height,
                                         interval.interval.denominator / interval.interval.numerator, fourcc } );
            }
            return results;
        }

        void v4l_mipi_subdev_device::set_frame_rate( uint32_t fps )
        {
            v4l2_subdev_frame_interval interval = {};
            interval.pad = SUBDEV_SOURCE_PAD;
            interval.interval = { 1, fps };
            if( xioctl( _sub_fd, VIDIOC_SUBDEV_S_FRAME_INTERVAL, &interval ) < 0 )
                throw linux_backend_exception( rsutils::string::from()
                                               << "xioctl(VIDIOC_SUBDEV_S_FRAME_INTERVAL) failed, errno=" << errno );
        }

        void v4l_mipi_subdev_device::set_format( stream_profile profile )
        {
            // The ISYS video node has no Z16, it takes the bus format that carries it
            if( profile.format == DEPTH_FORMAT )
                profile.format = DEPTH_BUS_FORMAT;
            v4l_mipi_device::set_format( profile );
        }

        // The ISYS sizeimage includes DMA over-allocation, so judge frames by the payload, with one line of slack
        uint32_t v4l_mipi_subdev_device::min_frame_size( const buffer & ) const
        {
            return _fmt.fmt.pix.bytesperline * ( _fmt.fmt.pix.height ? _fmt.fmt.pix.height - 1 : 0 );
        }

        void v4l_mipi_subdev_device::map_device_descriptor()
        {
            _sub_fd = open( _info.subdev_path.c_str(), O_RDWR | O_NONBLOCK );
            if( _sub_fd < 0 )
                throw linux_backend_exception( rsutils::string::from() << "Cannot open '" << _info.subdev_path
                                                                       << "', errno=" << errno );
            try
            {
                v4l_mipi_device::map_device_descriptor();
            }
            catch( ... )
            {
                ::close( _sub_fd );
                _sub_fd = -1;
                throw;
            }
        }

        void v4l_mipi_subdev_device::unmap_device_descriptor()
        {
            // An open subdev keeps the sensor busy, blocking the DFU node
            if( ::close( _sub_fd ) < 0 )
                LOG_WARNING( "Failed to close '" << _info.subdev_path << "', errno=" << errno );
            _sub_fd = -1;
            v4l_mipi_device::unmap_device_descriptor();
        }
    }  // namespace platform
}  // namespace librealsense
