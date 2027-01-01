// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-report.h"

#include <src/core/health-monitor-interface.h>
#include <rsutils/easylogging/easyloggingpp.h>

#include <map>
#include <mutex>


// What the callback gets
struct rs2_health_report : librealsense::health::health_report
{
    explicit rs2_health_report( librealsense::health::health_report && report )
        : librealsense::health::health_report( std::move( report ) )
    {
    }
};


namespace librealsense {
namespace health {


// The side of a health monitor that hands the reports out, wherever they come from
class health_publisher : public health_monitor_interface
{
public:
    void set_callback( rs2_health_callback_sptr callback ) override
    {
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        _callback.swap( callback );
    }

    int add_listener( report_listener listener ) override
    {
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        _listeners[++_last_listener_id] = std::move( listener );
        return _last_listener_id;
    }

    void remove_listener( int id ) override
    {
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        _listeners.erase( id );
    }

protected:
    void publish( health_report && report )
    {
        std::lock_guard< std::recursive_mutex > lock( _mutex );
        try
        {
            for( auto const & listener : _listeners )
                listener.second( report );
            // A copy, because the callback may set another one
            auto const callback = _callback;
            if( callback && ! report.is_empty() )
                callback->on_report( new rs2_health_report( std::move( report ) ) );
        }
        catch( std::exception const & e )
        {
            LOG_ERROR( "Exception in the health monitor callback: " << e.what() );
        }
        catch( ... )
        {
            LOG_ERROR( "Unknown exception in the health monitor callback" );
        }
    }

    // Held by control calls and while the callback runs, so stop() waits for the callback. Recursive because the callback
    // may make control calls.
    std::recursive_mutex _mutex;

private:
    rs2_health_callback_sptr _callback;
    std::map< int, report_listener > _listeners;
    int _last_listener_id = 0;
};


}  // namespace health
}  // namespace librealsense
