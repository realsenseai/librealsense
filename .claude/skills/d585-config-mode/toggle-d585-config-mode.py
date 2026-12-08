# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

"""Switch a D585 between dedicated color sensor / 3C (0) and dual RGB / 2C (1).
Usage: python toggle-d585-config-mode.py [0|1] [serial]   (no mode = toggle; no serial = first camera that can switch)"""
import sys
import time
import pyrealsense2 as rs

OPT = getattr( rs.option, 'sensors_config_mode', None )
if OPT is None:
    sys.exit( f"{rs.__file__} has no sensors_config_mode -- use a newer build (see SKILL.md)" )
NAMES = { 0: "Dedicated Color Sensor (3C)", 1: "Dual RGB (2C)" }

def name( d ):
    return d.get_info( rs.camera_info.name )

def can_switch( d ):
    try:
        return d.first_depth_sensor().supports( OPT )
    except Exception:
        return False

def find( sn=None ):
    """the camera with this serial, or the first one that can switch"""
    return next( ( d for d in rs.context().query_devices()
                   if ( d.get_info( rs.camera_info.serial_number ) == sn if sn else can_switch( d ))), None )

def why_not( d ):
    return f"{name( d )} cannot switch" + ( ": F SKUs are 3C only (IR-only covers)" if name( d ).endswith( 'F' ) else
                                           ": not a D5x5 that supports it, or FW older than 7.58.40897.13078" )

dev = find( sys.argv[2] if len( sys.argv ) > 2 else None )
if dev is None:
    sys.exit( "No such device" if len( sys.argv ) > 2 else
              "No camera that can switch. " + ( "; ".join( why_not( d ) for d in rs.context().query_devices() ) or "No device found" ))
sn = dev.get_info( rs.camera_info.serial_number )
depth = dev.first_depth_sensor()
if not depth.supports( OPT ):
    sys.exit( f"{sn}: {why_not( dev )}" )

cur = int( depth.get_option( OPT ))
new = int( sys.argv[1] ) if len( sys.argv ) > 1 else 1 - cur
print( f"{name( dev )} {sn}: current = {NAMES[cur]}" )
if new == cur:
    print( "Already in requested mode" )
    sys.exit()

depth.set_option( OPT, new )
print( f"Set to {NAMES[new]}, resetting..." )
dev.hardware_reset()

# wait for the device to re-enumerate under its new PID, then verify
time.sleep( 3 )
for _ in range( 30 ):
    try:
        d = find( sn )
        back = int( d.first_depth_sensor().get_option( OPT ))
        print( f"Back online as {name( d )}, mode = {NAMES[back]}" )
        break
    except Exception:
        time.sleep( 1 )
else:
    sys.exit( "Device did not come back within 30s" )
if back != new:
    sys.exit( f"Switch failed: expected {NAMES[new]}" )
