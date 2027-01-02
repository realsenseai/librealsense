## License: Apache 2.0. See LICENSE file in root directory.
## Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#####################################################
##                 Health Monitor                  ##
#####################################################

# Prints the errors, FW logs and temperatures that the camera sends on its own, next to a running pipeline, until Ctrl+C.
# FW logs need a FW that sends them, and the XML file of that FW to turn them into text.
# --record saves the streams and the health reports to a file, and --play gives the same reports from such a file.

import argparse
import datetime
import time
import pyrealsense2 as rs

parser = argparse.ArgumentParser( description = "Print the health of a camera" )
parser.add_argument( "--logs-xml", help = "XML file with the texts of the FW logs; no FW logs without it" )
parser.add_argument( "--save", metavar = "NAME", help = "also write NAME.csv, to read, and NAME.bin, the reports as sent" )
source = parser.add_mutually_exclusive_group()
source.add_argument( "--record", metavar = "FILE.db3", help = "record the streams and the health reports" )
source.add_argument( "--play", metavar = "FILE", help = "play a recording instead of using a camera, once" )
args = parser.parse_args()
if args.logs_xml and ( args.record or args.play ):
    parser.error( "--logs-xml needs the camera itself, without --record or --play" )

config = rs.config()
if args.record:
    config.enable_record_to_file( args.record )
if args.play:
    config.enable_device_from_file( args.play, repeat_playback = False )
pipe = rs.pipeline()
dev = pipe.start( config ).get_device()
health = rs.health_monitor( dev )
if not health:
    pipe.stop()
    raise SystemExit( "The recording has no health reports" if args.play else "The camera has no health monitor" )

csv = raw = logger = None
if args.save:
    csv = open( args.save + ".csv", "w" )
    raw = open( args.save + ".bin", "wb" )
    # The reports carry neither the camera nor a date: their times are ms on the camera's clock
    csv.write( f"# {dev.get_info( rs.camera_info.name )}, serial number {dev.get_info( rs.camera_info.serial_number )}, "
               f"FW {dev.get_info( rs.camera_info.firmware_version )}, started at Unix time {time.time():.0f}\n" )
    csv.write( "camera_time_ms,report_sequence,report_time_us,type,value,name\n" )
if args.logs_xml:
    logger = rs.firmware_logger( dev )
    with open( args.logs_xml ) as xml:
        logger.init_parser( xml.read() )


def on_report( report ):   # called on an SDK thread
    number, time_us = report.get_sequence_number(), report.get_report_time()   # as the camera sent them
    print( report.get_channel().name, "report", number, "at", time_us, "us" )
    for error in report.get_errors():
        print( "Error", error.code, error.description )
        if csv:
            csv.write( f'{error.timestamp:.3f},{number},{time_us},error,{error.code},"{error.description}"\n' )
    for log in report.get_logs():
        msg = logger.create_parsed_message()
        if logger.parse_log( log, msg ):
            print( "FW log", msg.get_severity(), msg.get_message() )
    for temperature in ( rs.health_temperature.soc, rs.health_temperature.projector, rs.health_temperature.imu ):
        celsius = report.get_temperature( temperature )
        if celsius is not None:
            print( temperature.name, "temperature", celsius )
            if csv:
                csv.write( f"{report.get_timestamp():.3f},{number},{time_us},temperature,{celsius},{temperature.name}\n" )
    if report.get_lost_items() or report.get_lost_reports():
        print( "Lost:", report.get_lost_items(), "items by the camera,", report.get_lost_reports(), "reports on the way" )
    if raw:
        raw.write( report.get_data() )


started = []
try:
    # Channels start and stop at any time: before, during or after streaming
    health.set_callback( on_report )
    for channel, period_ms in [ ( rs.health_channel.errors, 1000 ), ( rs.health_channel.temperatures, 5000 ) ]:
        health.start( channel, period_ms )
        started.append( channel )
    if logger:
        health.set_log_severity( rs.log_severity.warn )
        health.start( rs.health_channel.logs, 500 )
        started.append( rs.health_channel.logs )
    if args.play:
        dev.as_playback().seek( datetime.timedelta( 0 ) )   # it started to play before the channels
        while pipe.try_wait_for_frames()[0]:
            pass
    while not args.play:
        pipe.wait_for_frames()
except KeyboardInterrupt:
    pass
finally:
    for channel in started:
        health.stop( channel )
    pipe.stop()
    for file in ( csv, raw ):
        if file:
            file.close()
