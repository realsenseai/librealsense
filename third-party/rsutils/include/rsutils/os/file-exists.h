// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <cerrno>
#include <fstream>
#include <string>


namespace rsutils {
namespace os {


// True also for a file that is there but can't be opened, e.g. for lack of permission
inline bool file_exists( std::string const & filename )
{
    errno = 0;
    return std::ifstream( filename ).good() || errno != ENOENT;
}


}  // namespace os
}  // namespace rsutils
