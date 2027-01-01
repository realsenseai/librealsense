// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "v4l-mipi-device.h"

namespace librealsense
{
    namespace platform
    {
        // MIPI camera on a media-controller pipeline (e.g. Intel IPU6/IPU7 upstream): the sensor subdev holds the
        // controls and the frame rate, while format and resolution are fixed by the pipeline setup.
        class v4l_mipi_subdev_device : public v4l_mipi_device
        {
        public:
            using v4l_mipi_device::v4l_mipi_device;

            std::vector<stream_profile> get_profiles() const override;

        protected:
            int control_fd() const override { return _sub_fd; }
            void set_frame_rate(uint32_t fps) override;
            void set_format(stream_profile profile) override;
            uint32_t min_frame_size(const buffer&) const override;
            void map_device_descriptor() override;
            void unmap_device_descriptor() override;

        private:
            int _sub_fd = -1;
        };
    }  // namespace platform
}  // namespace librealsense
