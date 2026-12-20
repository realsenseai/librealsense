/* License: Apache 2.0. See LICENSE file in root directory.
   Copyright(c) 2026 RealSense, Inc. All Rights Reserved. */

/** \file rs_intent.h
* \brief Global Intent: declare up front which streams and graph-affecting control values a device will use
*/

#ifndef LIBREALSENSE_RS2_INTENT_H
#define LIBREALSENSE_RS2_INTENT_H

#ifdef __cplusplus
extern "C" {
#endif

#include "rs_types.h"

/**
* Declare the Intent: the streams the device will serve and the values of its bound (graph-affecting) controls.
* Streams not listed are disabled; bound controls not listed keep their current values. No control value is changed.
* Works only while no stream on the device runs, and replaces an Intent already set. Once set, only declared streams
* open, and bound controls cannot be written while streaming.
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[in] json    { "streams":  [ { "stream": "Depth", "index": 0, "format": "Z16", "width": 640, "height": 480, "fps": 30 } ],
*                      "controls": [ { "sensor": "Stereo Module", "option": "Emitter On Off", "value": false },
*                                    { "sensor": "Stereo Module", "composite_option": "Icr Control", "value": 2 } ] }
*                    Names are those of rs2_stream_to_string, rs2_format_to_string, RS2_CAMERA_INFO_NAME, rs2_option_to_string
*                    and rs2_composite_option_id_to_string. An option value may also be its value description.
*                    A composite option value is its first parameter.
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_set_intent( const rs2_device * device, const char * json, rs2_error ** error );

/**
* Run every check of rs2_set_intent, device side included, without storing the Intent. The error of either call may
* name the declared entry at fault as "Intent streams[N]" or "Intent controls[N]", N being its index in the input json.
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[in] json    Intent, as in rs2_set_intent
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_validate_intent( const rs2_device * device, const char * json, rs2_error ** error );

/**
* Clear the Intent, returning the device to its behavior without one. Works only while no stream on the device runs.
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
*/
void rs2_clear_intent( const rs2_device * device, rs2_error ** error );

/**
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return            Non-zero if an Intent is set on the device, by any application
*/
int rs2_is_intent_set( const rs2_device * device, rs2_error ** error );

/**
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return            Non-zero if any stream of the device runs, by any application; the Intent is set or cleared only when none does
*/
int rs2_is_intent_device_streaming( const rs2_device * device, rs2_error ** error );

/**
* Get the Intent set on the device, in the JSON form of rs2_set_intent, every bound control included. With no Intent set,
* "streams" is empty and the controls carry their current values.
* \param[in] device  RealSense device extendable to RS2_EXTENSION_INTENT_DEVICE
* \param[out] error  If non-null, receives any error that occurs during this call, otherwise, errors are ignored
* \return            JSON text; release with rs2_delete_raw_data
*/
const rs2_raw_data_buffer * rs2_get_intent( const rs2_device * device, rs2_error ** error );

#ifdef __cplusplus
}
#endif
#endif
