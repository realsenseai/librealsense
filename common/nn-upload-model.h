// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "notifications.h"

#include <librealsense2/rs.hpp>

#include <string>
#include <vector>

namespace rs2
{
    class ux_window;
    class viewer_model;

    // Uploads an NN model package and waits for the camera to come back from the reset that follows the install
    class nn_upload_manager : public process_manager
    {
    public:
        nn_upload_manager( device dev, context ctx, std::vector< uint8_t > package )
            : process_manager( "Load Weights" ), _dev( dev ), _ctx( ctx ), _package( std::move( package ) ) {}

    protected:
        void process_flow( std::function< void() > cleanup, invoker invoke ) override;

        device _dev;
        context _ctx;
        std::vector< uint8_t > _package;
    };

    // The Load Weights dialog, from picking the package to the result. A notification, so it stays up while the camera
    // restarts with the new weights and its panel is rebuilt
    struct nn_upload_notification_model : public process_notification_model
    {
        nn_upload_notification_model( device dev, context ctx );

        void draw_expanded( ux_window & win, std::string & error_message ) override;

    private:
        void draw_title( ux_window & win, const char * title );
        void draw_package( ux_window & win, std::string & error_message );
        void draw_status( ux_window & win, bool started, bool done, bool failed );
        void draw_footer( ux_window & win, bool busy, bool done );
        void start_pick();
        bool finish_pick( std::string & error_message );

        struct package_pick;
        std::shared_ptr< package_pick > _pick;  // while the file dialog is open

        device _dev;
        context _ctx;
        std::string _camera, _firmware;  // as the camera reported them when opened: it restarts during a load
        std::string _unsupported_reason;
        std::string _path;
        std::vector< uint8_t > _package;
    };

    // Whether a device accepts NN weights packages, and opening its Load Weights dialog
    class nn_upload_model
    {
    public:
        nn_upload_model( device dev ) : _loader( dev ) {}

        bool supported() const { return bool( _loader ); }
        void open( viewer_model & viewer ) const;

    private:
        nn_loader _loader;
    };
}
