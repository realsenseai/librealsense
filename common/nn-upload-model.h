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

        // Another upload to the same camera, of another package: a failed one is not run again
        std::shared_ptr< nn_upload_manager > retry( std::vector< uint8_t > package ) const
        {
            return std::make_shared< nn_upload_manager >( _dev, _ctx, std::move( package ) );
        }

    protected:
        void process_flow( std::function< void() > cleanup, invoker invoke ) override;

        device _dev;
        context _ctx;
        std::vector< uint8_t > _package;
    };

    struct nn_upload_notification_model : public process_notification_model
    {
        nn_upload_notification_model( std::shared_ptr< nn_upload_manager > manager );

        void draw_expanded( ux_window & win, std::string & error_message ) override;

    private:
        // Another package to try after a failure, picked in this dialog
        std::string _retry_path;
        std::vector< uint8_t > _retry_package;
    };

    // The "Load Weights" dialog of a device that accepts NN weights packages
    class nn_upload_model
    {
    public:
        nn_upload_model( device dev ) : _loader( dev ) {}

        bool supported() const { return bool( _loader ); }
        void open();
        void render( ux_window & window, viewer_model & viewer, device_model & model, std::string & error_message );

    private:
        void browse( std::string & error_message );
        void draw_package( ux_window & window, const std::string & serial, std::string & error_message );
        void draw_footer( ux_window & window, viewer_model & viewer, bool load_disabled );

        nn_loader _loader;
        bool _open_requested = false;
        std::string _unsupported_reason;
        std::string _path;
        std::vector< uint8_t > _package;
    };
}
