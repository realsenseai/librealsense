# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
"""Hardware-free contract test of the exact factory topology predicate.

Compile only the predicate from its owning source, against the real backend
device-info type; no private shared-library symbol or device is needed.
Run: python3 unit-tests/ds/test-d585-rgb-concurrency-topology.py
"""
from pathlib import Path
import subprocess
import tempfile


root = Path(__file__).resolve().parents[2]
source = (root / "src/ds/d500/d500-private.cpp").read_text()
start = source.index("        int d585_rgb_concurrency_dedicated_mi(")
end = source.index("{", start) + 1
depth = 1
while depth:
    depth += (source[end] == "{") - (source[end] == "}")
    end += 1
predicate = source[start:end]
harness = r'''
#include <src/platform/uvc-device-info.h>
#include <set>
#include <vector>
#include <iostream>
namespace librealsense { namespace ds {
constexpr uint16_t D585_2C_PROTO_PID = 0x0C07;
PREDICATE
} }
int main() {
    using namespace librealsense;
    auto make = [](std::initializer_list<uint16_t> mis, uint16_t pid = 0x0C07) {
        std::vector<platform::uvc_device_info> devices;
        for (auto mi : mis) {
            platform::uvc_device_info d;
            d.mi = mi; d.pid = pid; d.usb_conn_spec = platform::usb3_type;
            devices.push_back(d);
        }
        return devices;
    };
    int count = 0;
    auto check = [&](const std::vector<platform::uvc_device_info> & d, bool expected) {
        ++count;
        if ((ds::d585_rgb_concurrency_dedicated_mi(d) >= 0) != expected) {
            std::cerr << "topology case " << count << " failed\n";
            std::exit(1);
        }
    };
    check({}, false);
    for (uint16_t pd : {7, 9, 11, 13}) {
        uint16_t dedicated = pd + 5;
        auto d = make({0, 0, 0, 0, pd, dedicated});
        check(d, true);
        if (ds::d585_rgb_concurrency_dedicated_mi(d) != dedicated) std::abort();
        std::reverse(d.begin(), d.end());
        check(d, true);
        for (auto & device : d) device.usb_conn_spec = platform::usb_undefined;
        check(d, true);
        for (auto & device : d) device.usb_conn_spec = platform::usb2_type;
        check(d, false);
        for (auto & device : d) { device.usb_conn_spec = platform::usb3_type; device.is_mipi = true; }
        check(d, false);
        check(make({0, pd, uint16_t(pd + 2)}), false); // stock 2C PD + Mapping
        check(make({0, pd, uint16_t(pd + 3)}), false); // retired EP13 RGB POC
        check(make({0, pd, dedicated}, 0x0C08), false); // stock 3C PID
        check(make({0, pd}), false);
        check(make({pd, dedicated}), false);
        check(make({0, pd, dedicated, uint16_t(dedicated + 2)}), false);
    }
    check(make({0, 3, 15}, 0x0C08), false); // retired four-stream POC
    check(make({0, 8, 11}), false);
    check(make({0, 15, 18}), false);
    auto mixed = make({0, 11, 16}); mixed.back().pid = 0x0C08;
    check(mixed, false);
    std::cout << "PASS " << count << " topology cases\n";
}
'''.replace("PREDICATE", predicate)
# Header use is intentional: tests stay coupled to the backend's actual type.
harness = "#include <algorithm>\n#include <cstdlib>\n" + harness
with tempfile.TemporaryDirectory(prefix="d585-topology-") as directory:
    binary = str(Path(directory) / "test")
    subprocess.run(["c++", "-std=c++14", "-I", str(root), "-I", str(root / "include"),
                    "-I", str(root / "third-party/rsutils/include"), "-x", "c++", "-",
                    "-o", binary], input=harness, text=True, check=True)
    subprocess.run([binary], check=True)
