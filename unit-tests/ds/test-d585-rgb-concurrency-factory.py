# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
"""Compile the actual factory dispatch with inert constructor doubles.

Proves the Prototype concurrency layout selects its dedicated factory branch.
This does not instantiate device hardware or validate sensor constructors.
"""
from pathlib import Path
import re,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
def block(text,signature):
 start=text.index(signature);end=text.index('{',start)+1;depth=1
 while depth:
  depth+=(text[end]=='{')-(text[end]=='}');end+=1
 return text[start:end]
header=(root/'src/ds/d500/d500-private.h').read_text()
private=(root/'src/ds/d500/d500-private.cpp').read_text()
factory=(root/'src/ds/d500/d500-factory.cpp').read_text()
ids='\n'.join(re.findall(r'const uint16_t\s+\w*PID\s*=\s*0x[0-9a-fA-F]+;',header))
fixture=r'''
#include <src/platform/uvc-device-info.h>
#include <rsutils/string/from.h>
#include <memory>
#include <vector>
#include <set>
#include <cassert>
#include <algorithm>
#include <stdexcept>
#include <cstdio>
#define LOG_ERROR(...) ((void)0)
#define LOG_WARNING(...) ((void)0)
namespace librealsense {
std::string hexdump(uint16_t) {return "test";}
using invalid_value_exception = std::runtime_error;
namespace ds {
IDS
DUAL
TRIO
PREDICATE
TRIO_INTERFACES
bool is_partial_device_allowed(int) {return false;}
}
struct device_interface {
 int kind;bool attached=false;explicit device_interface(int k):kind(k){}
 void attach_rgb_session(){attached=true;}
};
struct d500_info:std::enable_shared_from_this<d500_info> {
 struct {std::vector<platform::uvc_device_info> uvc_devices;} _group;
 int get_context(){return 0;}
 std::shared_ptr<device_interface> create_device();
};
CLASSES
RGB_FACTORY
FACTORY
}
int main() {
 using namespace librealsense;
 auto info=std::make_shared<d500_info>();
 for(uint16_t pid:{ds::D585_2C_PROTO_PID,ds::D535_2C_PID,ds::D585_2C_PID,
                  ds::D585_3C_PROTO_PID,ds::D585F_PID,ds::D535F_PID}) {
  for(bool poc:{false,true}) {
   info->_group.uvc_devices.clear();
   for(uint16_t mi:(poc?std::vector<uint16_t>{0,13,18}:std::vector<uint16_t>{0,9,11})) {
    platform::uvc_device_info u;u.pid=pid;u.mi=mi;u.usb_conn_spec=platform::usb3_type;
    info->_group.uvc_devices.push_back(u);
   }
   const bool dual=ds::is_dual_rgb_pid(pid);
   const auto device=info->create_device();
   assert(device->kind==(pid==ds::D585_2C_PROTO_PID && poc?1:(dual?2:6)));
   assert(device->attached);
  }
 }
 for(uint16_t left:{12,14,16}) {
  info->_group.uvc_devices.clear();
  for(uint16_t mi:std::vector<uint16_t>{0,0,3,9,11,left,uint16_t(left+2)}) {
   platform::uvc_device_info u;u.pid=ds::D585_3RGB_PROTO_PID;u.mi=mi;
   u.usb_conn_spec=platform::usb3_type;info->_group.uvc_devices.push_back(u);
  }
  const auto trio=info->create_device();assert(trio->kind==8 && trio->attached);
  info->_group.uvc_devices.pop_back();
  bool rejected=false;
  try{info->create_device();}catch(const std::runtime_error&){rejected=true;}
  assert(rejected); // An incomplete Trio must not fall through to a regular 3C device.
 }
 info->_group.uvc_devices.clear();
 bool rejected=false;
 try{info->create_device();}catch(const std::runtime_error&){rejected=true;}
 assert(rejected);
 std::puts("PASS 12 factory dispatch cases, 3 Trio layouts, 3 incomplete Trio rejections and empty-device rejection");
}
'''
names=['rs5x5_rgb_concurrency_device','rs5x5_device','rs555_device','rs585_legacy_device','rs585s_device','rs5x5_dedicated_color_device','rs500_device','rs5x5_trio_device']
fixture=fixture.replace('IDS',ids).replace('DUAL',block(header,'inline bool is_dual_rgb_pid('))
fixture=fixture.replace('TRIO_INTERFACES',block(private,'std::pair< uint16_t, uint16_t > trio_rgb_control_interfaces('))
fixture=fixture.replace('TRIO',block(header,'inline bool is_trio_rgb_pid('))
fixture=fixture.replace('PREDICATE',block(private,'int d585_rgb_concurrency_dedicated_mi(') + '\n' +
                        block(header,'inline bool is_d585_rgb_concurrency_topology('))
fixture=fixture.replace('RGB_FACTORY',block(factory,'template< class Device >\n    static std::shared_ptr< device_interface > make_rgb_device('))
fixture=fixture.replace('FACTORY',block(factory,'std::shared_ptr< device_interface > d500_info::create_device('))
fixture=fixture.replace('CLASSES','\n'.join('struct '+name+':device_interface {explicit '+name+'(std::shared_ptr<const d500_info>):device_interface('+str(i+1)+'){} };' for i,name in enumerate(names)))
with tempfile.TemporaryDirectory() as tmp:
 cpp=Path(tmp)/'factory.cpp';cpp.write_text(fixture);out=Path(tmp)/'factory'
 subprocess.run(['c++','-std=c++14','-I',str(root),'-I',str(root/'include'),'-I',str(root/'third-party/rsutils/include'),str(cpp),'-o',str(out)],check=True)
 subprocess.run([str(out)],check=True)
