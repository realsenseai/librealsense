## License: Apache 2.0. See LICENSE file in root directory.
## Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#####################################################
##                  Global Intent                  ##
#####################################################

# Declares a Global Intent on an intent capable device (D585, D535): its default Depth and Color streams, with the emitter
# at its current value. Then streams them, shows an undeclared stream being refused, and runs a pipeline under an Intent.
# doc/intent.md describes the JSON.

import json
import time
import pyrealsense2 as rs


def default_profile( dev, stream, fmt ):   # with the sensor serving it
    return next( ( s, p.as_video_stream_profile() ) for s in dev.query_sensors() for p in s.get_stream_profiles()
                 if p.stream_type() == stream and p.format() == fmt and p.is_default() )


def stream_entry( name, fmt, p ):   # an Intent stream entry, in the SDK names the Intent takes
    return { "stream": name, "index": p.stream_index(), "output_format": fmt,
             "width": p.width(), "height": p.height(), "fps": p.fps() }


dev = next( ( d.as_intent_device() for d in rs.context().query_devices() if d.is_intent_device() ), None )
if not dev:
    raise SystemExit( "No intent capable device is connected" )
print( dev.get_info( rs.camera_info.name ), "current Intent (with none set, the bound controls at their current values):" )
print( dev.get_intent() )

# The default Depth and Color profiles, grouped by the sensor serving them. Every stream not listed is disabled.
declared = {}   # by sensor name: the sensor, its profiles and their Intent entries
for stream, fmt, name, fmt_name in [ ( rs.stream.depth, rs.format.z16, "Depth", "Z16" ), ( rs.stream.color, rs.format.rgb8, "Color", "RGB8" ) ]:
    sensor, p = default_profile( dev, stream, fmt )
    _, profiles, entries = declared.setdefault( sensor.get_info( rs.camera_info.name ), ( sensor, [], [] ) )
    profiles.append( p )
    entries.append( stream_entry( name, fmt_name, p ) )

intent = { "sensors": [] }
for name, ( sensor, _, entries ) in declared.items():
    item = { "sensor": name, "streams": entries }
    # A bound control is declared with the value it has when streams start: the Intent does not change it
    if sensor.is_depth_sensor():
        item["controls"] = [ { "option": "Emitter On Off", "value": bool( sensor.get_option( rs.option.emitter_on_off ) ) } ]
    intent["sensors"].append( item )
print( "Declaring:" )
print( json.dumps( intent, indent=2 ) )

dev.validate_intent( json.dumps( intent ) )   # optional: set_intent() runs the same checks
dev.set_intent( json.dumps( intent ) )
print( "Intent set, as the device returns it:" )
print( dev.get_intent() )

frames = 0
def on_frame( frame ):
    global frames
    frames += 1

for sensor, profiles, _ in declared.values():
    sensor.open( profiles )
    sensor.start( on_frame )
time.sleep( 2 )
for sensor, _, _ in declared.values():
    sensor.stop()
    sensor.close()
print( f"Streamed {frames} frames of the declared streams" )

# A stream the Intent does not declare is refused
depth_sensor = dev.first_depth_sensor()
infrared = next( p for p in depth_sensor.get_stream_profiles() if p.stream_type() == rs.stream.infrared )
try:
    depth_sensor.open( infrared )
    depth_sensor.close()
except RuntimeError as e:
    print( f"Opening {infrared.stream_name()}: {e}" )
dev.clear_intent()

# A pipeline can declare the streams it resolved: start() sets the Intent and stop() clears it
cfg = rs.config()
cfg.enable_device( dev.get_info( rs.camera_info.serial_number ) )
cfg.enable_stream( rs.stream.depth )
cfg.set_as_intent( True )
pipe = rs.pipeline()
pipe.start( cfg )
for _ in range( 30 ):
    pipe.wait_for_frames()
pipe.stop()
print( "Pipeline streamed 30 framesets under its own Intent; Intent set now:", dev.is_intent_set() )
