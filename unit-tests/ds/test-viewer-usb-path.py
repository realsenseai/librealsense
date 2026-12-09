#!/usr/bin/env python3
# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
"""Compile the Viewer attachment guard; simulate only the Windows OS property API."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
linux = r'''
#include <cassert>
#include <iostream>
#include "tools/realsense-viewer/usb-path.h"
int main() {
    using rs2::matches_viewer_usb_path;
    assert(matches_viewer_usb_path("anything", ""));
    assert(matches_viewer_usb_path("/sys/usb2/2-4/2-4:1.0/video4linux/video1", "2-4"));
    assert(matches_viewer_usb_path("/sys/usb2/2-4:1.0/video1", "2-4"));
    assert(!matches_viewer_usb_path("/sys/usb2/2-40/2-40:1.0", "2-4"));
    assert(!matches_viewer_usb_path("/sys/usb2/2-4/2-4:1.0", "2-7"));
    assert(!matches_viewer_usb_path("", "2-4"));
    assert(matches_viewer_usb_path("/sys/usb2/2-4.1/2-4.1:1.0", "2-4.1"));
    assert(!matches_viewer_usb_path("/sys/usb2/2-4.1/2-4.1:1.0", "2-4"));
    std::cout << "PASS 8 Linux attachment guard cases\n";
}
'''
windows_h = r'''
#pragma once
#include <cstddef>
using ULONG = unsigned long;
using DEVINST = unsigned long;
constexpr ULONG CR_SUCCESS=0, CR_BUFFER_SMALL=26, CM_LOCATE_DEVNODE_NORMAL=0;
constexpr ULONG CM_DRP_LOCATION_PATHS=0x24, REG_MULTI_SZ=7;
int CM_Locate_DevNodeW(DEVINST *, wchar_t *, ULONG);
int CM_Get_Parent(DEVINST *, DEVINST, ULONG);
int CM_Get_DevNode_Registry_PropertyW(DEVINST, ULONG, ULONG *, void *, ULONG *, ULONG);
'''
windows = r'''
#include <cassert>
#include <cstring>
#include <iostream>
#include "tools/realsense-viewer/usb-path.h"
int fail=0, calls=0;
std::wstring instance;
const wchar_t locations[]=L"PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(13)\0alternate-path\0";
int CM_Locate_DevNodeW(DEVINST *n, wchar_t *id, ULONG) {
    ++calls; instance=id; *n=1; return fail==1 ? 1 : 0;
}
int CM_Get_Parent(DEVINST *p, DEVINST n, ULONG) {
    assert(n==1); *p=42; return fail==2 ? 1 : 0;
}
int CM_Get_DevNode_Registry_PropertyW(DEVINST n, ULONG key, ULONG *type,
                                     void *data, ULONG *bytes, ULONG) {
    assert(n==42 && key==CM_DRP_LOCATION_PATHS);
    *type=fail==3 ? 1 : REG_MULTI_SZ;
    if(!data) {*bytes=sizeof(locations); return fail==4 ? 1 : CR_BUFFER_SMALL;}
    assert(*bytes>=sizeof(locations)); std::memcpy(data,locations,sizeof(locations));
    return fail==5 ? 1 : CR_SUCCESS;
}
int main() {
    using rs2::matches_viewer_usb_path;
    std::string location="PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(13)";
    std::string dual=R"(\\?\usb#vid_38e5&pid_0c07&mi_0b#6&2f212ca2&0&000b#{guid}\global)";
    std::string trio=R"(\\?\usb#vid_38e5&pid_0c09&mi_00#6&1077dced&0&0000#{guid}\global)";
    assert(matches_viewer_usb_path(dual, "") && calls==0);
    assert(matches_viewer_usb_path(dual, location));
    assert(instance==L"USB\\vid_38e5&pid_0c07&mi_0b\\6&2f212ca2&0&000b");
    assert(matches_viewer_usb_path(trio, location));
    assert(!matches_viewer_usb_path(trio, "PCIROOT(0)#PCI(1400)#USBROOT(0)#USB(14)"));
    assert(!matches_viewer_usb_path("not-a-device", location));
    assert(!matches_viewer_usb_path("usb#vid_38e5", location));
    for(fail=1; fail<=5; ++fail) assert(!matches_viewer_usb_path(dual,location));
    fail=0; assert(matches_viewer_usb_path(trio,"alternate-path"));
    std::cout << "PASS 12 Windows attachment guard cases (OS API simulated)\n";
}
'''
with tempfile.TemporaryDirectory(prefix="viewer-usb-guard-") as directory:
    tmp = Path(directory)
    (tmp / "windows.h").write_text(windows_h)
    (tmp / "cfgmgr32.h").write_text('#include "windows.h"\n')
    for name, text, flags in [("linux", linux, []), ("windows", windows, ["-D_WIN32"])]:
        source = tmp / (name + ".cpp")
        source.write_text(text)
        binary = tmp / name
        subprocess.run(["c++", "-std=c++14", "-I", str(tmp), "-I", str(root),
                        *flags, str(source), "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True)
