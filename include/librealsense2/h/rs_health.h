/* License: Apache 2.0. See LICENSE file in root directory.
   Copyright(c) 2026 RealSense, Inc. All Rights Reserved. */

/** \file rs_health.h
* \brief Frames of RS2_STREAM_HEALTH: errors, FW logs and temperatures that the camera reports on its own
*
* The metadata has the numbers that the camera gave the report, which wrap:
* - RS2_FRAME_METADATA_FRAME_COUNTER, 0 to 255, counts the reports of the channel from its start
* - RS2_FRAME_METADATA_FRAME_TIMESTAMP, 32 bits of microseconds (71.6 minutes), one clock for all the channels
*
* rs2_get_frame_number and rs2_get_frame_timestamp (in milliseconds) return them with the wraps counted. The first
* timestamp is within the first 71.6 minutes, even if the camera has run for longer.
* rs2_get_frame_data returns the report as the camera sent it, header included.
*/

#ifndef LIBREALSENSE_RS2_HEALTH_H
#define LIBREALSENSE_RS2_HEALTH_H

#ifdef __cplusplus
extern "C" {
#endif

#include "rs_types.h"

/** \brief Health channels. Each is a stream of its own, of this index, with its own period option. */
typedef enum rs2_health_channel
{
    RS2_HEALTH_CHANNEL_ERRORS,       /**< Every error the camera detects, with its time */
    RS2_HEALTH_CHANNEL_LOGS,         /**< FW log records, for a FW logger parser. Not every FW sends them */
    RS2_HEALTH_CHANNEL_TEMPERATURES, /**< Temperatures the camera measures */
    RS2_HEALTH_CHANNEL_METRICS,      /**< Performance figures; only the raw report is available */
    RS2_HEALTH_CHANNEL_COUNT
} rs2_health_channel;
const char * rs2_health_channel_to_string( rs2_health_channel channel );

/** \brief Temperatures of a RS2_HEALTH_CHANNEL_TEMPERATURES frame. A camera may measure only some of them. */
typedef enum rs2_health_temperature
{
    RS2_HEALTH_TEMPERATURE_SOC,       /**< The camera's processor */
    RS2_HEALTH_TEMPERATURE_PROJECTOR,
    RS2_HEALTH_TEMPERATURE_IMU,
    RS2_HEALTH_TEMPERATURE_COUNT
} rs2_health_temperature;
const char * rs2_health_temperature_to_string( rs2_health_temperature temperature );

/**
* What was lost since the previous frame of the channel
* \param[in] frame      Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[out] items     Errors or log records that the camera dropped; can be null
* \param[out] reports   Reports that were lost on their way from the camera, also in RS2_FRAME_METADATA_HEALTH_LOST_REPORTS; can be null
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_frame_get_lost( const rs2_frame * frame, unsigned int * items, unsigned int * reports, rs2_error ** error );

/**
* Number of errors in a frame
* \param[in] frame      Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               0 for a frame of another channel, or when there is nothing to report
*/
int rs2_health_frame_get_errors_count( const rs2_frame * frame, rs2_error ** error );

/**
* One error of a frame
* \param[in] frame         Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[in] index         0 to rs2_health_frame_get_errors_count - 1, the oldest error first
* \param[out] code         The camera's error code; can be null
* \param[out] description  Name of the error, valid as long as the frame; can be null
* \param[out] timestamp    When the error occurred, on the clock of rs2_get_frame_timestamp; can be null
* \param[out] error        If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_health_frame_get_error( const rs2_frame * frame, int index, int * code, const char ** description,
                                 rs2_time_t * timestamp, rs2_error ** error );

/**
* Number of FW log records in a frame
* \param[in] frame      Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               0 for a frame of another channel, or when there is nothing to report
*/
int rs2_health_frame_get_logs_count( const rs2_frame * frame, rs2_error ** error );

/**
* One FW log record of a frame, for rs2_parse_firmware_log
* \param[in] frame      Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[in] index      0 to rs2_health_frame_get_logs_count - 1, the oldest record first
* \param[out] error     If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return               Log message; release it with rs2_delete_fw_log_message
*/
rs2_firmware_log_message * rs2_health_frame_get_log( const rs2_frame * frame, int index, rs2_error ** error );

/**
* A temperature of a frame
* \param[in] frame        Frame extendable to RS2_EXTENSION_HEALTH_FRAME
* \param[in] temperature  Which temperature
* \param[out] celsius     The temperature, in degrees Celsius; unchanged when there is none
* \param[out] error       If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return                 0 when the camera did not measure this temperature, or for a frame of another channel
*/
int rs2_health_frame_get_temperature( const rs2_frame * frame, rs2_health_temperature temperature, float * celsius,
                                      rs2_error ** error );

#ifdef __cplusplus
}
#endif
#endif
