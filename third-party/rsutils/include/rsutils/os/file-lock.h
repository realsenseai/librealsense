// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <string>


namespace rsutils {
namespace os {


// Exclusive lock between processes, held on a file (created if needed) for the lifetime of the object.
// The OS releases it if the process dies.
class file_lock
{
public:
    // Waits up to 5 seconds for the lock; throws runtime_error if it can't be taken.
    explicit file_lock( std::string const & filename );
    ~file_lock();
    file_lock( file_lock const & ) = delete;
    file_lock & operator=( file_lock const & ) = delete;

private:
#ifdef _WIN32
    void * _file;
#else
    int _file;
#endif
};


}  // namespace os
}  // namespace rsutils
