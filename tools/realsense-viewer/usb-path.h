// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <algorithm>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <cfgmgr32.h>
#endif

namespace rs2
{
    // A physical attachment remains stable when a Prototype mode changes its PID and UVC MIs.
    inline bool matches_viewer_usb_path( std::string const & physical_port,
                                         std::string const & requested_path )
    {
        if( requested_path.empty() )
            return true;
#ifdef _WIN32
        auto first = physical_port.find( '#' );
        if( first == std::string::npos )
            return false;
        auto second = physical_port.find( '#', first + 1 );
        auto third = physical_port.find( '#', second == std::string::npos ? second : second + 1 );
        if( second == std::string::npos || third == std::string::npos )
            return false;
        std::string id = "USB\\" + physical_port.substr( first + 1, second - first - 1 )
            + "\\" + physical_port.substr( second + 1, third - second - 1 );
        std::wstring instance( id.begin(), id.end() );
        DEVINST interface_node, composite_node;
        if( CM_Locate_DevNodeW( &interface_node, &instance[0], CM_LOCATE_DEVNODE_NORMAL ) != CR_SUCCESS
            || CM_Get_Parent( &composite_node, interface_node, 0 ) != CR_SUCCESS )
            return false;
        ULONG bytes = 0, type = 0;
        if( CM_Get_DevNode_Registry_PropertyW( composite_node, CM_DRP_LOCATION_PATHS,
                &type, nullptr, &bytes, 0 ) != CR_BUFFER_SMALL
            || type != REG_MULTI_SZ || ! bytes || bytes > 65536 || bytes % sizeof( wchar_t ) )
            return false;
        std::vector< wchar_t > paths( bytes / sizeof( wchar_t ) + 1, 0 );
        if( CM_Get_DevNode_Registry_PropertyW( composite_node, CM_DRP_LOCATION_PATHS,
                &type, paths.data(), &bytes, 0 ) != CR_SUCCESS || type != REG_MULTI_SZ )
            return false;
        std::wstring expected( requested_path.begin(), requested_path.end() );
        for( auto it = paths.begin(); it != paths.end() && *it; )
        {
            auto end = std::find( it, paths.end(), L'\0' );
            if( std::wstring( it, end ) == expected )
                return true;
            it = end == paths.end() ? end : end + 1;
        }
        return false;
#else
        return physical_port.find( "/" + requested_path + "/" ) != std::string::npos
            || physical_port.find( "/" + requested_path + ":" ) != std::string::npos;
#endif
    }
}
