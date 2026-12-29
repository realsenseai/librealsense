/* License: Apache 2.0. See LICENSE file in root directory.
   Copyright(c) 2026 RealSense, Inc. All Rights Reserved. */

/** \file rs_health.h
* \brief Health monitor: errors, FW logs and temperatures that the camera sends on its own, with no polling
*
* A recorder (rs2_create_record_device) also saves the reports of the channels that are started, whether or not there is a
* callback; reports from before the first frame are saved together with it, or when
* the recorder is deleted if there is none. A device read from such a file has a health
* monitor too, which gives the same reports while the file plays.
*/

#ifndef LIBREALSENSE_RS2_HEALTH_H
#define LIBREALSENSE_RS2_HEALTH_H

#ifdef __cplusplus
extern "C" {
#endif

#include "rs_types.h"

/** \brief Health channels. Each one is started and stopped on its own and has its own period. */
typedef enum rs2_health_channel
{
    RS2_HEALTH_CHANNEL_ERRORS,       /**< Errors the camera reports, with their times. It may leave out repeats of the same error */
    RS2_HEALTH_CHANNEL_LOGS,         /**< FW log records, for a FW logger parser. Not every FW sends them */
    RS2_HEALTH_CHANNEL_TEMPERATURES, /**< Temperatures the camera measures */
    RS2_HEALTH_CHANNEL_METRICS,      /**< Performance figures; only the raw report is available */
    RS2_HEALTH_CHANNEL_COUNT
} rs2_health_channel;
const char * rs2_health_channel_to_string( rs2_health_channel channel );

/** \brief State of a health channel */
typedef enum rs2_health_channel_state
{
    RS2_HEALTH_CHANNEL_STATE_OFF,    /**< Not started by this application */
    RS2_HEALTH_CHANNEL_STATE_ACTIVE, /**< Reports arrive on time */
    RS2_HEALTH_CHANNEL_STATE_PAUSED, /**< The file is not playing */
    RS2_HEALTH_CHANNEL_STATE_SILENT, /**< Reports are overdue, e.g. over GMSL while the video streams run at different rates, or the
                                          file has none for the channel */
    RS2_HEALTH_CHANNEL_STATE_COUNT
} rs2_health_channel_state;
const char * rs2_health_channel_state_to_string( rs2_health_channel_state state );

/** \brief Temperatures of a RS2_HEALTH_CHANNEL_TEMPERATURES report. A camera may measure only some of them. */
typedef enum rs2_health_temperature
{
    RS2_HEALTH_TEMPERATURE_SOC,       /**< The camera's processor */
    RS2_HEALTH_TEMPERATURE_PROJECTOR,
    RS2_HEALTH_TEMPERATURE_IMU,
    RS2_HEALTH_TEMPERATURE_COUNT
} rs2_health_temperature;
const char * rs2_health_temperature_to_string( rs2_health_temperature temperature );

typedef struct rs2_health_report rs2_health_report;
typedef struct rs2_health_callback rs2_health_callback;

/** Receives each report that has data. The report belongs to the callback: release it with rs2_delete_health_report. */
typedef void ( *rs2_health_callback_ptr )( rs2_health_report * report, void * user );

/**
* Set the callback that receives the reports of every channel, instead of the one set before.
* It is called on an SDK thread, one report at a time, and does not delay the streams of a camera; for a device read from a
* file it is the thread that reads the file, so the callback must not control the playback. Reports without data are not
* passed to it. While the errors channel is active, the error polling (RS2_OPTION_ERROR_POLLING_ENABLED) pauses: errors arrive
* in reports, not as notifications. If the polling is on, an error from just before the channel started still comes as a
* notification. An error soon after the start, and the last error when the channel stops, may come both ways. The callback must
* not release the last handle of the device.
* The call waits for a running callback to return, so that then the previous `user` can be freed. To stop receiving reports,
* stop the channels: a null callback is an error.
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] on_report  Called for each report
* \param[in] user       Passed to the callback as is
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_set_callback( const rs2_device * device, rs2_health_callback_ptr on_report, void * user, rs2_error ** error );

/**
* Same as rs2_health_set_callback, for a C++ callback object
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] callback   Callback object; the SDK takes ownership of it and calls its release()
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_set_callback_cpp( const rs2_device * device, rs2_health_callback * callback, rs2_error ** error );

/**
* Start a channel, or change the period of one that is started. Works before, during and after streaming.
* When the camera refuses, the call fails and nothing changes. The channel is stopped when the device is destroyed.
* For a device read from a file, the reports come when they came in the recording, whatever the period, while a sensor
* streams. When nothing was streamed in the recording, starting a channel plays the file: to start more than one from its
* beginning, pause the playback (rs2_playback_device_pause) before, and resume it after.
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] channel    Channel to start
* \param[in] period_ms  Time between reports. The camera refuses a period that it does not support. New errors do not wait for it
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_start( const rs2_device * device, rs2_health_channel channel, unsigned int period_ms, rs2_error ** error );

/**
* Stop a channel. Once it returns, the callback is not called for the channel, unless the call is made by the callback.
* Stopping a channel that is not started does nothing. If the camera does not answer, the channel is off here all the same.
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] channel    Channel to stop
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_stop( const rs2_device * device, rs2_health_channel channel, rs2_error ** error );

/**
* State of a channel
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] channel    Channel to query
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               The channel's state now
*/
rs2_health_channel_state rs2_health_get_state( const rs2_device * device, rs2_health_channel channel, rs2_error ** error );

/**
* Set the lowest severity of the records in RS2_HEALTH_CHANNEL_LOGS. Can be called before or after the channel starts.
* For a device read from a file it changes nothing: all the recorded records come.
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[in] severity   Any but RS2_LOG_SEVERITY_DEBUG, which the camera does not send; RS2_LOG_SEVERITY_NONE for no records
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_set_log_severity( const rs2_device * device, rs2_log_severity severity, rs2_error ** error );

/**
* The lowest severity of the records in RS2_HEALTH_CHANNEL_LOGS
* \param[in] device     Device extendable to RS2_EXTENSION_HEALTH_MONITOR
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               The severity set last, RS2_LOG_SEVERITY_WARN by default
*/
rs2_log_severity rs2_health_get_log_severity( const rs2_device * device, rs2_error ** error );

/**
* Release a report
* \param[in] report     Report received by the callback
*/
void rs2_delete_health_report( rs2_health_report * report );

/**
* The channel that a report belongs to
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
rs2_health_channel rs2_health_report_get_channel( const rs2_health_report * report, rs2_error ** error );

/**
* When the camera sent the report
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               Milliseconds on the camera's clock, one clock for all the channels. It is the clock of the IMU
*                       hardware timestamps, but starts within its first 72 minutes even if the camera has run for longer.
*                       It is rs2_health_report_get_report_time in ms, plus 2^32 microseconds for each time that wrapped
*/
rs2_time_t rs2_health_report_get_timestamp( const rs2_health_report * report, rs2_error ** error );

/**
* The number that the camera gave to the report
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               0 to 255, and then 0 again. Each channel counts on its own, from 0 when it is turned on. Reports without
*                       data are counted but not passed to the callback, so a gap does not mean that a report was lost: use
*                       rs2_health_report_get_lost for that
*/
unsigned int rs2_health_report_get_sequence_number( const rs2_health_report * report, rs2_error ** error );

/**
* When the camera sent the report, as the camera tells it. See rs2_health_report_get_timestamp for a time that does not wrap.
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               Microseconds on the camera's 32-bit clock, which starts again from 0 every 71.6 minutes
*/
unsigned int rs2_health_report_get_report_time( const rs2_health_report * report, rs2_error ** error );

/**
* What was lost since the previous report of the channel that the callback received
* \param[in] report     Health report
* \param[out] items     Errors or log records that the camera dropped; can be null
* \param[out] reports   Reports that did not reach the SDK; can be null
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_report_get_lost( const rs2_health_report * report, unsigned int * items, unsigned int * reports, rs2_error ** error );

/**
* Number of errors in a report
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               0 for a report of another channel
*/
int rs2_health_report_get_errors_count( const rs2_health_report * report, rs2_error ** error );

/**
* One error of a report
* \param[in] report        Health report
* \param[in] index         0 to rs2_health_report_get_errors_count - 1, the oldest error first
* \param[out] code         The camera's error code; can be null
* \param[out] description  Name of the error, valid as long as the report; can be null
* \param[out] timestamp    When the error occurred, on the clock of rs2_health_report_get_timestamp; can be null
* \param[out] error        If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_report_get_error( const rs2_health_report * report, int index, int * code, const char ** description,
                                  rs2_time_t * timestamp, rs2_error ** error );

/**
* Number of FW log records in a report
* \param[in] report     Health report
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               0 for a report of another channel
*/
int rs2_health_report_get_logs_count( const rs2_health_report * report, rs2_error ** error );

/**
* One FW log record of a report, for rs2_parse_firmware_log
* \param[in] report     Health report
* \param[in] index      0 to rs2_health_report_get_logs_count - 1, the oldest record first
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               Log message; release it with rs2_delete_fw_log_message
*/
rs2_firmware_log_message * rs2_health_report_get_log( const rs2_health_report * report, int index, rs2_error ** error );

/**
* A temperature of a report
* \param[in] report       Health report
* \param[in] temperature  Which temperature
* \param[out] celsius     The temperature, in degrees Celsius; unchanged when there is none
* \param[out] error       If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return                 0 when the camera did not measure this temperature, or for a report of another channel
*/
int rs2_health_report_get_temperature( const rs2_health_report * report, rs2_health_temperature temperature, float * celsius,
                                       rs2_error ** error );

/**
* The report as the camera sent it, header included
* \param[in] report     Health report
* \param[out] size      Size of the report in bytes; can be null
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               Data that is valid as long as the report
*/
const unsigned char * rs2_health_report_get_data( const rs2_health_report * report, int * size, rs2_error ** error );

#ifdef __cplusplus
}
#endif
#endif
