// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/platform/hid-raw-device.h>
#include <src/platform/uvc-device.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>


namespace librealsense
{
    // How the reports of the on-device tracker reach the host. The camera runs its tracker from start() to stop().
    class pose_transport
    {
    public:
        // A report as the camera sent it, starting at the report ID; bytes can follow its message
        using report_callback = std::function< void( const uint8_t * data, size_t size ) >;

        virtual ~pose_transport() = default;

        // Calls the callback on another thread for each report, from the first one. Throws, with nothing left running,
        // when the camera refuses.
        virtual void start( report_callback callback ) = 0;
        virtual void stop() noexcept = 0;

        virtual std::string get_path() const = 0;
    };


    // USB: a vendor HID collection, whose power state is the tracker's
    class hid_pose_transport : public pose_transport
    {
    public:
        explicit hid_pose_transport( std::shared_ptr< platform::hid_raw_device > hid );

        // A firmware without the tracker refuses every power state
        bool has_tracker();

        void start( report_callback callback ) override;
        void stop() noexcept override;
        std::string get_path() const override;

    private:
        bool set_tracker_mode( bool on );
        bool is_tracker_mode_on();

        std::shared_ptr< platform::hid_raw_device > _hid;
    };


    // GMSL: a stream multiplexed on the IR node, one report per frame
    class mux_pose_transport : public pose_transport
    {
    public:
        static const platform::muxed_stream STREAM;

        explicit mux_pose_transport( std::shared_ptr< platform::uvc_device > stream );

        // Whether the node has the frames of the pose
        bool is_carried();

        void start( report_callback callback ) override;
        void stop() noexcept override;
        std::string get_path() const override;

    private:
        std::shared_ptr< platform::uvc_device > _stream;
        platform::stream_profile _profile{};
    };
}
