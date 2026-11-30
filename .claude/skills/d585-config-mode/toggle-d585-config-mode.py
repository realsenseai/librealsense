# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Switch a D585 between dedicated color sensor / 3C (0) and dual RGB / 2C (1).
Usage: python toggle-d585-config-mode.py [0|1] [serial]   (no mode = toggle; no serial = first device)"""
import sys
import time
import pyrealsense2 as rs

OPT = getattr( rs.option, 'sensors_config_mode', None )
if OPT is None:
    sys.exit( f"{rs.__file__} has no sensors_config_mode -- use a newer build (see SKILL.md)" )
NAMES = { 0: "Dedicated Color Sensor (3C)", 1: "Dual RGB (2C)" }

def find( sn=None ):
    return next( ( d for d in rs.context().query_devices()
                   if sn is None or d.get_info( rs.camera_info.serial_number ) == sn ), None )

dev = find( sys.argv[2] if len( sys.argv ) > 2 else None )
if dev is None:
    sys.exit( "No device found" )
sn = dev.get_info( rs.camera_info.serial_number )
depth = dev.first_depth_sensor()
if not depth.supports( OPT ):
    sys.exit( f"{dev.get_info( rs.camera_info.name )} {sn} does not support sensors_config_mode" )

cur = int( depth.get_option( OPT ))
new = int( sys.argv[1] ) if len( sys.argv ) > 1 else 1 - cur
print( f"{dev.get_info( rs.camera_info.name )} {sn}: current = {NAMES[cur]}" )
if new == cur:
    sys.exit( "Already in requested mode" )

depth.set_option( OPT, new )
print( f"Set to {NAMES[new]}, resetting..." )
dev.hardware_reset()

# wait for the device to re-enumerate under its new PID, then verify
time.sleep( 3 )
for _ in range( 30 ):
    try:
        d = find( sn )
        print( f"Back online as {d.get_info( rs.camera_info.name )}, mode = {NAMES[int( d.first_depth_sensor().get_option( OPT ))]}" )
        break
    except Exception:
        time.sleep( 1 )
else:
    sys.exit( "Device did not come back within 30s" )
