## License: Apache 2.0. See LICENSE file in root directory.
## Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""
Set camera_position, occupancy_grid_params, depth_mapping_params and planefit_params
for the occupancy grid and labeled point cloud streams of a D5x5 camera.

Usage: python d5x5_set_depth_mapping_params.py [params.json]
Defaults to d5x5_depth_mapping_params.json next to this script. Only the keys in the
file change; the camera keeps the rest. The first write to a never-configured camera
must include camera_position. Each param is described in doc/perception.md#parameters.
planefit_params needs FW 7.62.47636.19103 or later; older FW rejects it with UNKNOWN_KEY.
"""

import json
import os
import sys
import pyrealsense2 as rs

path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "d5x5_depth_mapping_params.json")
with open(path) as f:
    params = json.load(f)

# Compact: the whole JSON document has to fit in 1016 bytes
params_str = json.dumps(params, separators=(",", ":"))
print("Setting", len(params_str), "bytes from", path)

devices = rs.context().query_devices()
if len(devices) == 0:
    raise SystemExit("No RealSense device found")

dev = devices[0]
print(dev.get_info(rs.camera_info.name),
      "| PID", dev.get_info(rs.camera_info.product_id),
      "| FW", dev.get_info(rs.camera_info.firmware_version))

# D585 legacy keeps its Depth Mapping Camera; the other D585s serve the params on the Perception sensor
cameras = [s for s in dev.query_sensors() if s.is_depth_mapping_sensor()]
depth_mapping_sensor = cameras[0].as_depth_mapping_sensor() if cameras else dev.first_perception_sensor()
try:
    # Blocks until the camera has applied the params or rejected them
    depth_mapping_sensor.set_depth_mapping_params(params_str)
except RuntimeError as e:
    raise SystemExit(f"Set failed: {e}")

print("Set OK; camera params now:")
print(json.dumps(json.loads(depth_mapping_sensor.get_depth_mapping_params()), indent=2))
