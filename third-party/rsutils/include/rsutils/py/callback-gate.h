// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <pybind11/pybind11.h>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>


namespace rsutils {
namespace py {


// Once Python starts exiting it refuses the GIL to native threads: it ends them (<= 3.13, an abort if any
// catch( ... ) above swallows the unwind) or leaves them waiting forever (3.14). An atexit hook closes this
// gate while Python is still alive; callbacks then stop asking for the GIL.
// pybind11 has no API for this; Python 3.15 adds one (PEP 788, PyThreadState_EnsureFromView) to replace it.
class callback_gate
{
    std::mutex _m;
    std::condition_variable _cv;
    bool _open = true;
    int _in_flight = 0;

public:
    static callback_gate & instance()  // one per extension module: pybind11 modules hide their symbols
    {
        // Intentionally leaked: callback threads can still access it during Python shutdown.
        static callback_gate * gate = new callback_gate;
        return *gate;
    }

    bool enter()
    {
        std::lock_guard< std::mutex > lock( _m );
        if( ! _open )
            return false;
        ++_in_flight;
        return true;
    }

    void leave()
    {
        std::lock_guard< std::mutex > lock( _m );
        --_in_flight;
        _cv.notify_all();
    }

    // Call without the GIL: a running callback may be waiting for it. Waits up to max_wait for running callbacks.
    void close()
    {
        auto const max_wait = std::chrono::seconds( 2 );
        std::unique_lock< std::mutex > lock( _m );
        _open = false;
        _cv.wait_for( lock, max_wait, [this] { return ! _in_flight; } );
    }

    static void close_at_exit()
    {
        pybind11::module_::import( "atexit" ).attr( "register" )( pybind11::cpp_function( [] {
            pybind11::gil_scoped_release release;
            instance().close();
        } ) );
    }
};


// Holds the GIL inside the gate; false (no GIL) once the gate is closed
class gil_in_gate
{
    bool const _entered;
    std::unique_ptr< pybind11::gil_scoped_acquire > _gil;

public:
    gil_in_gate()
        : _entered( callback_gate::instance().enter() )
    {
        if( _entered )
            _gil.reset( new pybind11::gil_scoped_acquire );
    }
    ~gil_in_gate()
    {
        _gil.reset();
        if( _entered )
            callback_gate::instance().leave();
    }
    explicit operator bool() const { return _entered; }
};


// Wraps a Python callback converted by pybind11 so it is called and released only through the gate. Once closed,
// calls are dropped and the callback is leaked: freeing it needs the GIL.
template< class... Args >
std::function< void( Args... ) > gated( std::function< void( Args... ) > && fn )
{
    if( ! fn )
        return {};
    std::shared_ptr< std::function< void( Args... ) > > f( new std::function< void( Args... ) >( std::move( fn ) ),
                                                            []( std::function< void( Args... ) > * p )
                                                            {
                                                                gil_in_gate gil;
                                                                if( gil )
                                                                    delete p;
                                                            } );
    return [f]( Args... args )
    {
        gil_in_gate gil;
        if( ! gil )
            return;
        try
        {
            ( *f )( std::forward< Args >( args )... );
        }
        catch( pybind11::error_already_set const & e )
        {
            throw std::runtime_error( e.what() );  // freeing a Python error needs the GIL, so convert while we hold it
        }
    };
}


}  // namespace py
}  // namespace rsutils
