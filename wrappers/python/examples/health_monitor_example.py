## License: Apache 2.0. See LICENSE file in root directory.
## Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#####################################################
##                 Health Monitor                  ##
#####################################################

# Prints the errors, FW logs and temperatures that the camera sends on its own, next to a depth stream, until Ctrl+C.
# They can be recorded with the other streams, and printed again from the file.
# FW logs need a FW that sends them, and the XML file of that FW to turn them into text.

import argparse
import pyrealsense2 as rs

parser = argparse.ArgumentParser( description = "Print the health of a camera, live or recorded" )
parser.add_argument( "--logs-xml", help = "XML file with the texts of the FW logs; no FW logs without it" )
group = parser.add_mutually_exclusive_group()
group.add_argument( "--record", metavar = "FILE", help = "also record to this file" )
group.add_argument( "--playback", metavar = "FILE", help = "read a recorded file instead of a camera" )
args = parser.parse_args()

channels = [rs.health_channel.errors, rs.health_channel.temperatures]
if args.logs_xml:
    channels.append( rs.health_channel.logs )

config = rs.config()
if args.playback:
    config.enable_device_from_file( args.playback, repeat_playback = False )   # all its streams
else:
    config.enable_stream( rs.stream.depth )
    for channel in channels:
        config.enable_stream( rs.stream.health, int( channel ), rs.format.health_report, 0 )
    if args.record:
        config.enable_record_to_file( args.record )

pipe = rs.pipeline()
dev = pipe.start( config ).get_device()   # raises when the camera has no health monitor

health = next( ( s for s in dev.query_sensors() if s.is_health_sensor() ), None )
if health and not args.playback:
    health.set_option( rs.option.health_temperatures_period, 5000 )   # ms
    health.set_option( rs.option.health_log_severity, int( rs.log_severity.warn ) )

logger = None
if args.logs_xml:
    logger = rs.firmware_logger( dev )
    with open( args.logs_xml ) as xml:
        logger.init_parser( xml.read() )


def print_health( frame ):
    for error in frame.get_errors():
        print( f"{error.timestamp:.3f} ms: error {error.code} {error.description}" )
    if logger:
        for log in frame.get_logs():
            msg = logger.create_parsed_message()
            if logger.parse_log( log, msg ):
                print( "FW log", msg.get_severity(), msg.get_message() )
    for temperature in ( rs.health_temperature.soc, rs.health_temperature.projector, rs.health_temperature.imu ):
        celsius = frame.get_temperature( temperature )
        if celsius is not None:
            print( f"{frame.get_timestamp():.3f} ms: {temperature.name} temperature {celsius}" )
    if frame.get_lost_items() or frame.get_lost_reports():
        print( "Lost:", frame.get_lost_items(), "items by the camera,", frame.get_lost_reports(), "reports on the way" )


try:
    while True:
        ok, frames = pipe.try_wait_for_frames()
        if not ok:
            break   # the end of the file, or no frames from the camera
        for frame in frames:   # a report comes once, with the first frameset after it
            if frame.is_health_frame():
                print_health( frame.as_health_frame() )
except KeyboardInterrupt:
    pass
finally:
    pipe.stop()
