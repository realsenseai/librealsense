// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "v4l-mipi-device.h"

#include "v4l-mipi-logic.h"
#include "v4l-product-ids.h"
#include <src/librealsense-exception.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <cstring>

#ifdef RS2_USE_CUDA_ZEROCOPY
#include "../cuda/cuda-frame-memory.h"  // rs_frame_zc_enabled
#endif

#include <errno.h>
#include <sys/ioctl.h>

namespace librealsense
{
    namespace platform
    {
        v4l_mipi_device::v4l_mipi_device(const uvc_device_info& info, bool use_memory_map):
            v4l_uvc_meta_device(info,use_memory_map)
        {
            // USERPTR video buffers here are DMA targets of the capture hardware (see buffer). The metadata
            // node stays on MMAP: its buffers are tiny and the SDK never hands them to consumers.
            _userptr_dma = true;
            _md_use_memory_map = true;
        }

        bool v4l_mipi_device::use_userptr_capture()
        {
#ifdef RS2_USE_CUDA_ZEROCOPY
            return rs_frame_zc_enabled();
#else
            return false;
#endif
        }

        void v4l_mipi_device::map_device_descriptor()
        {
            v4l_uvc_meta_device::map_device_descriptor();
            if( _use_memory_map )
                return;
            // The USERPTR path supports single-planar capture only; keep MMAP for a multi-planar node.
            if( _dev.buf_type != V4L2_BUF_TYPE_VIDEO_CAPTURE )
            {
                LOG_DEBUG( "MIPI " << _name << ": multi-planar capture, using MMAP buffers" );
                _use_memory_map = true;
                return;
            }
            // Ask the driver before any buffer exists: a queue without USERPTR rejects the memory type (EINVAL).
            v4l2_requestbuffers req = {};
            req.type = _dev.buf_type;
            req.memory = V4L2_MEMORY_USERPTR;
            if( xioctl( _fd, VIDIOC_REQBUFS, &req ) < 0 && errno == EINVAL )
            {
                LOG_WARNING( "MIPI " << _name << ": driver does not support USERPTR capture, using MMAP buffers" );
                _use_memory_map = true;
            }
        }

        v4l_mipi_device::~v4l_mipi_device()
        {}

        bool v4l_mipi_device::get_pu(rs2_option opt, int32_t& value) const
        {
            v4l2_ext_control control{v4l_mipi_logic::option_to_cid(opt), 0, 0, 0};
            // Extract the control group from the underlying control query
            v4l2_ext_controls ctrls_block { control.id&0xffff0000, 1, 0, 0, 0, &control};

            if (xioctl(_fd, VIDIOC_G_EXT_CTRLS, &ctrls_block) < 0)
            {
                if (errno == EIO || errno == EAGAIN || errno == EBUSY) // TODO: Log?
                    return false;

                throw linux_backend_exception(rsutils::string::from()
                                              << "xioctl(VIDIOC_G_EXT_CTRLS) failed on option " << rs2_option_to_string(opt)
                                              << ", errno=" << errno );
            }

            if (opt == RS2_OPTION_ENABLE_AUTO_EXPOSURE)
                control.value = (V4L2_EXPOSURE_MANUAL==control.value) ? 0 : 1;
            value = control.value;

            return true;
        }

        bool v4l_mipi_device::set_pu(rs2_option opt, int32_t value)
        {
            v4l2_ext_control control{v4l_mipi_logic::option_to_cid(opt), 0, 0, value};
            if (opt == RS2_OPTION_ENABLE_AUTO_EXPOSURE)
                control.value = value ? V4L2_EXPOSURE_APERTURE_PRIORITY : V4L2_EXPOSURE_MANUAL;

            // Extract the control group from the underlying control query
            v4l2_ext_controls ctrls_block{ control.id & 0xffff0000, 1, 0, 0, 0, &control };
            if (xioctl(_fd, VIDIOC_S_EXT_CTRLS, &ctrls_block) < 0)
            {
                if (errno == EIO || errno == EAGAIN || errno == EBUSY) // TODO: Log?
                    return false;

                throw linux_backend_exception(rsutils::string::from()
                                              << "xioctl(VIDIOC_S_EXT_CTRLS) failed on option " << rs2_option_to_string(opt)
                                              << ", value=" << value << ", errno=" << errno );
            }

            return true;
        }

        bool v4l_mipi_device::set_xu(const extension_unit& xu, uint8_t control, const uint8_t* data, int size)
        {
            const uint32_t cid = v4l_mipi_logic::xu_to_cid(xu,control,is_d5xx_product_line(_info.pid));
            v4l2_ext_control xctrl{cid, uint32_t(size), 0, 0};

            // size > 8 cannot fit in xctrl.value/value64 - always the byte pointer. For size <= 8
            // the compound-vs-scalar choice is ambiguous (e.g. an 8-byte compound array that must
            // go through p_u8, not value64) - query V4L2_CTRL_FLAG_HAS_PAYLOAD to
            // disambiguate. If the query fails the CID is unlikely to exist and the S_EXT_CTRLS
            // below will fail anyway; falling back to the size-based scalar routing is fine there.
            bool use_pointer = size > 8;
            if( ! use_pointer )
            {
                v4l2_query_ext_ctrl qctrl{};
                qctrl.id = cid;
                if( ioctl(_fd, VIDIOC_QUERY_EXT_CTRL, &qctrl) == 0 )
                    use_pointer = (qctrl.flags & V4L2_CTRL_FLAG_HAS_PAYLOAD) != 0;
            }
            if (use_pointer)
                xctrl.p_u8 = const_cast<uint8_t*>(data);
            else switch (size)
            {
                case 1: xctrl.value   = *(reinterpret_cast<const uint8_t*>(data)); break;
                case 2: xctrl.value   = *reinterpret_cast<const uint16_t*>(data); break; // TODO check signed/unsigned
                case 4: xctrl.value   = *reinterpret_cast<const int32_t*>(data); break;
                case 8: xctrl.value64 = *reinterpret_cast<const int64_t*>(data); break;
                default: xctrl.p_u8 = const_cast<uint8_t*>(data); // unreachable: use_pointer is true when size > 8
            }

            if (v4l_mipi_logic::is_auto_exposure_control(control))
                xctrl.value = xctrl.value ? V4L2_EXPOSURE_APERTURE_PRIORITY : V4L2_EXPOSURE_MANUAL;

            // Extract the control group from the underlying control query
            v4l2_ext_controls ctrls_block { xctrl.id&0xffff0000, 1, 0, 0, 0, &xctrl };

            int retVal = xioctl(_fd, VIDIOC_S_EXT_CTRLS, &ctrls_block);
            if (retVal < 0)
            {
                if (errno == EIO || errno == EAGAIN || errno == EBUSY) // TODO: Log?
                    return false;

                throw linux_backend_exception(rsutils::string::from()
                                              << "xioctl(VIDIOC_S_EXT_CTRLS) failed on control "
                                              << static_cast< int >( control ) << ", errno=" << errno );
            }
            return true;
        }

        bool v4l_mipi_device::get_xu(const extension_unit& xu, uint8_t control, uint8_t* data, int size) const
        {
            v4l2_ext_control xctrl{v4l_mipi_logic::xu_to_cid(xu,control,is_d5xx_product_line(_info.pid)), uint32_t(size), 0, 0};
            xctrl.p_u8 = data;

            v4l2_ext_controls ext {xctrl.id & 0xffff0000, 1, 0, 0, 0, &xctrl};

            // the ioctl fails once when performing send and receive right after it
            // it succeeds on the second time
            int tries = 2;
            while(tries--)
            {
                int ret = xioctl(_fd, VIDIOC_G_EXT_CTRLS, &ext);
                if (ret < 0)
                {
                    // exception is thrown if the ioctl fails twice
                    continue;
                }

                if (v4l_mipi_logic::is_auto_exposure_control(control))
                  xctrl.value = (V4L2_EXPOSURE_MANUAL == xctrl.value) ? 0 : 1;

                // used to parse the data when only a value is returned (e.g. laser power),
                // and not a pointer to a buffer of data (e.g. gvd)
                if (size < sizeof(__s64))
                    memcpy(data,(void*)(&xctrl.value), size);

                return true;
            }

            // sending error on ioctl failure
            if (errno == EIO || errno == EAGAIN || errno == EBUSY) // TODO: Log?
                return false;
            throw linux_backend_exception(rsutils::string::from() << "xioctl(VIDIOC_G_EXT_CTRLS) failed on control " << static_cast<int>(control) << ", errno=" << errno);
        }

        control_range v4l_mipi_device::get_xu_range(const extension_unit& xu, uint8_t control, int len) const
        {
            v4l2_query_ext_ctrl xctrl_query{};
            xctrl_query.id = v4l_mipi_logic::xu_to_cid(xu,control,is_d5xx_product_line(_info.pid));

            if(0 > ioctl(_fd,VIDIOC_QUERY_EXT_CTRL,&xctrl_query)){
                throw linux_backend_exception(rsutils::string::from() << "xioctl(VIDIOC_QUERY_EXT_CTRL) failed, errno=" << errno);
            }
            // The driver registers controls the FW lacks as disabled
            if( xctrl_query.flags & V4L2_CTRL_FLAG_DISABLED )
                throw not_implemented_exception( rsutils::string::from() << xctrl_query.name << " is disabled by the driver" );

            // A scalar control, or a byte-array control of the requested length
            if ((xctrl_query.elems != 1 && xctrl_query.elems != static_cast<__u32>(len)) ||
                (xctrl_query.minimum < std::numeric_limits<int32_t>::min()) ||
                (xctrl_query.maximum > std::numeric_limits<int32_t>::max()))
                throw linux_backend_exception(rsutils::string::from() << "Mipi Control range for " << xctrl_query.name
                    << " is not compliant with backend interface: [min,max,default,step]:\n"
                    << xctrl_query.minimum << ", " << xctrl_query.maximum << ", "
                    << xctrl_query.default_value << ", " << xctrl_query.step
                    << "\n Elements = " << xctrl_query.elems);

            if (v4l_mipi_logic::is_auto_exposure_control(control))
                return {0, 1, 1, 1};
            return { static_cast<int32_t>(xctrl_query.minimum), static_cast<int32_t>(xctrl_query.maximum),
                     static_cast<int32_t>(xctrl_query.step), static_cast<int32_t>(xctrl_query.default_value)};
        }

        control_range v4l_mipi_device::get_pu_range(rs2_option option) const
        {
            // Auto controls range is trimed to {0,1} range
            if(option >= RS2_OPTION_ENABLE_AUTO_EXPOSURE && option <= RS2_OPTION_ENABLE_AUTO_WHITE_BALANCE)
            {
                static const int32_t min = 0, max = 1, step = 1, def = 1;
                control_range range(min, max, step, def);

                return range;
            }

            struct v4l2_query_ext_ctrl query = {};
            query.id = v4l_mipi_logic::option_to_cid(option);
            if (xioctl(_fd, VIDIOC_QUERY_EXT_CTRL, &query) < 0)
            {
                // Some controls (exposure, auto exposure, auto hue) do not seem to work on V4L2
                // Instead of throwing an error, return an empty range. This will cause this control to be omitted on our UI sample.
                // TODO: Figure out what can be done about these options and make this work
                query.minimum = query.maximum = 0;
            }

            control_range range(query.minimum, query.maximum, query.step, query.default_value);

            return range;
        }

        void v4l_mipi_device::set_metadata_attributes(buffers_mgr& buf_mgr, __u32 bytesused, uint8_t* md_start)
        {
            buf_mgr.set_md_attributes(bytesused, md_start);
        }

        __u32 v4l_mipi_device::get_payload_size(const v4l2_buffer& buf, const buffer& video) const
        {
            // The driver reports the encoded size of a compressed frame only in its own (MMAP) buffers; a USERPTR one is
            // reported full. Zeros fill the rest of it, and neither a JPEG nor an H.264 frame ends with a zero byte.
            bool const compressed = val_in_range( _profile.format, { 0x4d4a5047U, 0x48323634U } );  // MJPG, H264
            if( _use_memory_map || ! compressed )
                return buf.bytesused;

            auto const data = video.get_frame_start();
            auto end = std::min( buf.bytesused, video.get_length_frame_only() );
            for( uint64_t word; end >= sizeof( word ); end -= sizeof( word ) )  // whole words first, for speed
            {
                std::memcpy( &word, data + end - sizeof( word ), sizeof( word ) );
                if( word )
                    break;
            }
            while( end && ! data[end - 1] )
                --end;
            return end ? end : buf.bytesused;
        }

        void v4l_mipi_device::streamoff() const
        {
            if (is_platform_jetson())
                return v4l_uvc_meta_device::streamoff();

            // IPU6: stop metadata first, then video
            if (_md_fd != -1)
                stream_off(_md_fd, _md_type);
            v4l_uvc_device::streamoff();
        }

        bool v4l_mipi_device::is_platform_jetson() const
        {
            v4l2_capability cap = get_dev_capabilities(_name);

            std::string driver_str = reinterpret_cast<char*>(cap.driver);
            // checking if "tegra" is part of the driver string
            size_t pos = driver_str.find("tegra");
            return pos != std::string::npos;
        }

        bool v4l_mipi_device::is_platform_camss() const
        {
            v4l2_capability cap = get_dev_capabilities(_name);

            // The driver string is "qcom-camss"
            std::string driver_str = reinterpret_cast<char*>(cap.driver);
            return driver_str.find("camss") != std::string::npos;
        }
    }  // namespace platform
}  // namespace librealsense
