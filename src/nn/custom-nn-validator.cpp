// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "custom-nn-validator.h"
#include "custom-nn-frame.h"
#include "nn-info.h"

#include <src/global_timestamp_reader.h>
#include <src/core/notification.h>

namespace librealsense {

custom_nn_validator::custom_nn_validator( describe_fn describe,
                                          std::weak_ptr< time_diff_keeper > tf_keeper,
                                          std::shared_ptr< global_time_option > global_time,
                                          std::weak_ptr< notifications_processor > notifications )
    : processing_block( "Custom NN validator" )
{
    auto on_frame = [this, describe, tf_keeper, global_time, notifications]( rs2::frame f, const rs2::frame_source & source )
    {
        auto nn = dynamic_cast< custom_nn_frame * >( (frame_interface *)f.get() );
        if( ! nn )
            return;
        auto description = describe();
        nn->set_description( description );
        if( ! nn->is_valid() )
            return;  // logged by the parser
        if( nn->get_status() == RS2_NN_STATUS_LOAD_FAILED && ! _load_failed_logged.exchange( true ) )
            LOG_ERROR( nn->get_status_message() );
        rs2_metadata_type generation = 0;
        nn->find_metadata( RS2_FRAME_METADATA_NN_MODEL_GENERATION, &generation );
        if( description && generation && uint32_t( generation ) != description->generation
            && ! _other_model_logged.exchange( true ) )
            LOG_WARNING( "The camera runs a Custom NN model other than the installed one; its tensors are not "
                         "described until the camera is reset" );
        // Every frame after a DSP crash says so; report it once, the application decides to stop
        if( nn->get_status() == RS2_NN_STATUS_DSP_FAULT && ! _dsp_fault_reported.exchange( true ) )
        {
            LOG_ERROR( nn->get_status_message() );
            if( auto n = notifications.lock() )
                n->raise_notification( { RS2_NOTIFICATION_CATEGORY_HARDWARE_ERROR, 0, RS2_LOG_SEVERITY_ERROR,
                                         nn->get_status_message() } );
        }

        // The UVC sensor stamped the frame before its payload was read
        rs2_metadata_type hw_us = 0;
        nn->find_metadata( RS2_FRAME_METADATA_FRAME_TIMESTAMP, &hw_us );
        double ts = hw_us / 1000.;
        auto domain = RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK;
        auto keeper = tf_keeper.lock();
        if( keeper && global_time->is_true() )
        {
            bool ready = false;
            auto const global = keeper->get_system_hw_time( ts, ready );
            if( ready )
            {
                ts = global;
                domain = RS2_TIMESTAMP_DOMAIN_GLOBAL_TIME;
            }
        }
        nn->set_timestamp( ts );
        nn->set_timestamp_domain( domain );
        source.frame_ready( f );
    };
    set_processing_callback( std::make_shared< rs2::frame_processor_callback< decltype( on_frame ) > >( on_frame ) );
}

}  // namespace librealsense
