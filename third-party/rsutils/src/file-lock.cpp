// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <rsutils/os/file-lock.h>
#include <rsutils/time/timer.h>

#include <chrono>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif


namespace rsutils {
namespace os {


static constexpr std::chrono::seconds TIMEOUT( 5 );
static constexpr std::chrono::milliseconds POLL_INTERVAL( 10 );


template< class T >
static bool wait_for_lock( T try_lock )
{
    for( time::timer t( TIMEOUT ); ! t.has_expired(); std::this_thread::sleep_for( POLL_INTERVAL ) )
        if( try_lock() )
            return true;
    return false;
}


#ifdef _WIN32

file_lock::file_lock( std::string const & filename )
    : _file( CreateFileA( filename.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr ) )
{
    if( _file != INVALID_HANDLE_VALUE )
    {
        OVERLAPPED overlapped = {};
        if( wait_for_lock( [&]() { return LockFileEx( _file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &overlapped ) != 0; } ) )
            return;
        CloseHandle( _file );
    }
    throw std::runtime_error( "failed to lock " + filename );
}

file_lock::~file_lock()
{
    OVERLAPPED overlapped = {};
    UnlockFileEx( _file, 0, 1, 0, &overlapped );
    CloseHandle( _file );
}

#else

// Read-only is enough for flock, and lets a user lock a file that a sudo run created
file_lock::file_lock( std::string const & filename )
    : _file( open( filename.c_str(), O_RDONLY | O_CREAT | O_CLOEXEC, 0644 ) )
{
    if( _file != -1 )
    {
        if( wait_for_lock( [this]() { return flock( _file, LOCK_EX | LOCK_NB ) == 0; } ) )
            return;
        close( _file );
    }
    throw std::runtime_error( "failed to lock " + filename );
}

file_lock::~file_lock()
{
    flock( _file, LOCK_UN );  // explicit: a forked child may still hold a copy of the descriptor
    close( _file );
}

#endif


}  // namespace os
}  // namespace rsutils
