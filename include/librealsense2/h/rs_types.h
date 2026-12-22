/* License: Apache 2.0. See LICENSE file in root directory.
   Copyright(c) 2017 RealSense, Inc. All Rights Reserved. */

/** \file rs_types.h
* \brief
* Exposes RealSense structs
*/

#ifndef LIBREALSENSE_RS2_TYPES_H
#define LIBREALSENSE_RS2_TYPES_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/** \brief Category of the librealsense notification. */
typedef enum rs2_notification_category{
    RS2_NOTIFICATION_CATEGORY_FRAMES_TIMEOUT,               /**< Frames didn't arrived within 5 seconds */
    RS2_NOTIFICATION_CATEGORY_FRAME_CORRUPTED,              /**< Received partial/incomplete frame */
    RS2_NOTIFICATION_CATEGORY_HARDWARE_ERROR,               /**< Error reported from the device */
    RS2_NOTIFICATION_CATEGORY_HARDWARE_EVENT,               /**< General Hardeware notification that is not an error */
    RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR,                /**< Received unknown error from the device */
    RS2_NOTIFICATION_CATEGORY_FIRMWARE_UPDATE_RECOMMENDED,  /**< Current firmware version installed is not the latest available */
    RS2_NOTIFICATION_CATEGORY_POSE_RELOCALIZATION,          /**< A relocalization event has updated the pose provided by a pose sensor */
    RS2_NOTIFICATION_CATEGORY_COUNT                         /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
} rs2_notification_category;
const char* rs2_notification_category_to_string(rs2_notification_category category);

/** \brief Exception types are the different categories of errors that RealSense API might return. */
typedef enum rs2_exception_type
{
    RS2_EXCEPTION_TYPE_UNKNOWN,
    RS2_EXCEPTION_TYPE_CAMERA_DISCONNECTED,      /**< Device was disconnected, this can be caused by outside intervention, by internal firmware error or due to insufficient power */
    RS2_EXCEPTION_TYPE_BACKEND,                  /**< Error was returned from the underlying OS-specific layer */
    RS2_EXCEPTION_TYPE_INVALID_VALUE,            /**< Invalid value was passed to the API */
    RS2_EXCEPTION_TYPE_WRONG_API_CALL_SEQUENCE,  /**< Function precondition was violated */
    RS2_EXCEPTION_TYPE_NOT_IMPLEMENTED,          /**< The method is not implemented at this point */
    RS2_EXCEPTION_TYPE_DEVICE_IN_RECOVERY_MODE,  /**< Device is in recovery mode and might require firmware update */
    RS2_EXCEPTION_TYPE_IO,                       /**< IO Device failure */
    RS2_EXCEPTION_TYPE_COUNT                     /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
} rs2_exception_type;
const char* rs2_exception_type_to_string(rs2_exception_type type);

/** \brief Distortion model: defines how pixel coordinates should be mapped to sensor coordinates. */
typedef enum rs2_distortion
{
    RS2_DISTORTION_NONE                  , /**< Rectilinear images. No distortion compensation required. */
    RS2_DISTORTION_MODIFIED_BROWN_CONRADY, /**< Equivalent to Brown-Conrady distortion, except that tangential distortion is applied to radially distorted points */
    RS2_DISTORTION_INVERSE_BROWN_CONRADY , /**< Equivalent to Brown-Conrady distortion, except undistorts image instead of distorting it */
    RS2_DISTORTION_FTHETA                , /**< F-Theta fish-eye distortion model */
    RS2_DISTORTION_BROWN_CONRADY         , /**< Unmodified Brown-Conrady distortion model */
    RS2_DISTORTION_KANNALA_BRANDT4       , /**< Four parameter Kannala Brandt distortion model */
    RS2_DISTORTION_COUNT                   /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
} rs2_distortion;
const char* rs2_distortion_to_string(rs2_distortion distortion);

/** \brief Video stream intrinsics. */
typedef struct rs2_intrinsics
{
    int           width;     /**< Width of the image in pixels */
    int           height;    /**< Height of the image in pixels */
    float         ppx;       /**< Horizontal coordinate of the principal point of the image, as a pixel offset from the left edge */
    float         ppy;       /**< Vertical coordinate of the principal point of the image, as a pixel offset from the top edge */
    float         fx;        /**< Focal length of the image plane, as a multiple of pixel width */
    float         fy;        /**< Focal length of the image plane, as a multiple of pixel height */
    rs2_distortion model;    /**< Distortion model of the image */
    float         coeffs[5]; /**< Distortion coefficients. Order for Brown-Conrady: [k1, k2, p1, p2, k3]. Order for F-Theta Fish-eye: [k1, k2, k3, k4, 0]. Other models are subject to their own interpretations */
} rs2_intrinsics;

/** \brief Motion device intrinsics: scale, bias, and variances. */
typedef struct rs2_motion_device_intrinsic
{
    /* \internal
    * Scale X       cross axis  cross axis  Bias X \n
    * cross axis    Scale Y     cross axis  Bias Y \n
    * cross axis    cross axis  Scale Z     Bias Z */
    float data[3][4];          /**< Interpret data array values */

    float noise_variances[3];  /**< Variance of noise for X, Y, and Z axis */
    float bias_variances[3];   /**< Variance of bias for X, Y, and Z axis */
} rs2_motion_device_intrinsic;

/** \brief 3D coordinates with origin at topmost left corner of the lense,
     with positive Z pointing away from the camera, positive X pointing camera right and positive Y pointing camera down */
typedef struct rs2_vertex
{
    float xyz[3];
} rs2_vertex;

/** \brief Point of a device colored point cloud (RS2_FORMAT_XYZRGB32F): rs2_vertex coordinates in meters, then the color.
     a is 0xFF when the color is valid and 0 when the point has no color (b, g, r are 0 then) */
typedef struct rs2_colored_vertex
{
    float xyz[3];
    unsigned char bgra[4];
} rs2_colored_vertex;

/** \brief Pixel location within 2D image. (0,0) is the topmost, left corner. Positive X is right, positive Y is down */
typedef struct rs2_pixel
{
    int ij[2];
} rs2_pixel;

/** \brief 3D vector in Euclidean coordinate space */
typedef struct rs2_vector
{
    float x, y, z;
}rs2_vector;

/** \brief Quaternion used to represent rotation  */
typedef struct rs2_quaternion
{
    float x, y, z, w;
}rs2_quaternion;

/** \brief Pose of a tracking device.
    On D585 the pose API is beta and subject to change. There, velocity and angular_velocity are in the body (camera)
    frame (world velocity is the pose rotation applied to them), and acceleration, angular_acceleration and
    mapper_confidence are not provided (always 0). */
typedef struct rs2_pose
{
    rs2_vector      translation;          /**< X, Y, Z values of translation, in meters (relative to initial position)                                    */
    rs2_vector      velocity;             /**< X, Y, Z values of velocity, in meters/sec                                                                  */
    rs2_vector      acceleration;         /**< X, Y, Z values of acceleration, in meters/sec^2                                                            */
    rs2_quaternion  rotation;             /**< Qi, Qj, Qk, Qr components of rotation as represented in quaternion rotation (relative to initial position) */
    rs2_vector      angular_velocity;     /**< X, Y, Z values of angular velocity, in radians/sec                                                         */
    rs2_vector      angular_acceleration; /**< X, Y, Z values of angular acceleration, in radians/sec^2                                                   */
    unsigned int    tracker_confidence;   /**< Pose confidence 0x0 - Failed, 0x1 - Low, 0x2 - Medium, 0x3 - High, see rs2_tracker_confidence                */
    unsigned int    mapper_confidence;    /**< Pose map confidence 0x0 - Failed, 0x1 - Low, 0x2 - Medium, 0x3 - High                                      */
} rs2_pose;

/** \brief Covariance of a pose: 6x6 over [translation (m), rotation (rad)], in the frame of the pose, as its upper triangle row by row */
typedef struct rs2_pose_covariance
{
    float pose[21];     /**< (0,0) (0,1) .. (0,5) (1,1) .. (1,5) .. (5,5); the rotation error is applied on the left of the pose rotation */
    int   valid;        /**< 0 when the tracker gives no covariance (not initialized, inertial only); pose[] is then all zeros */
} rs2_pose_covariance;

/** \brief Object detection result from algorithm */
typedef struct rs2_object_detection
{
    int class_id;       /**< Object class/category identifier */
    int score;          /**< Detection confidence score 0-100 */
    int top_left_x;     /**< Top-left corner pixel X coordinate */
    int top_left_y;     /**< Top-left corner pixel Y coordinate */
    int bottom_right_x; /**< Bottom-right corner pixel X coordinate */
    int bottom_right_y; /**< Bottom-right corner pixel Y coordinate */
    float depth;        /**< Distance to detected object in meters, as computed by firmware */
    rs2_vector world_position;    /**< COM X, Y, Z in camera coordinates, meters. Valid only when center_of_mass_valid is nonzero */
    float center_of_mass_x;       /**< COM column in source-image pixels. Valid only when center_of_mass_valid is nonzero */
    float center_of_mass_y;       /**< COM row in source-image pixels. Valid only when center_of_mass_valid is nonzero */
    int center_of_mass_valid;     /**< Nonzero when world_position, center_of_mass_x and center_of_mass_y are valid */
} rs2_object_detection;

/** \brief Element type of a neural-network output tensor */
typedef enum rs2_nn_dtype
{
    RS2_NN_DTYPE_S16,   /**< Signed 16-bit integer */
    RS2_NN_DTYPE_U16,   /**< Unsigned 16-bit integer */
    RS2_NN_DTYPE_S8,    /**< Signed 8-bit integer */
    RS2_NN_DTYPE_U8,    /**< Unsigned 8-bit integer */
    RS2_NN_DTYPE_F32,   /**< 32-bit float */
    RS2_NN_DTYPE_COUNT  /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
} rs2_nn_dtype;
const char* rs2_nn_dtype_to_string(rs2_nn_dtype dtype);

/** \brief Inference status of a Custom NN frame (RS2_FRAME_METADATA_NN_STATUS); rs2_custom_nn_frame_get_status_message says what to do */
typedef enum rs2_nn_status
{
    RS2_NN_STATUS_OK,               /**< The frame carries the network's output */
    RS2_NN_STATUS_NO_DESCRIPTION,   /**< The camera has no model description */
    RS2_NN_STATUS_TOO_LARGE,        /**< The output didn't fit the frame */
    RS2_NN_STATUS_TENSOR_INVALID,   /**< The output was invalid */
    RS2_NN_STATUS_LOAD_FAILED,      /**< The model didn't load, or a new one is installed and the camera needs a reset */
    RS2_NN_STATUS_INFERENCE_FAILED, /**< Inference failed on this frame */
    RS2_NN_STATUS_DSP_FAULT,        /**< The model crashed the camera's DSP; every frame says so until the camera is reset */
    RS2_NN_STATUS_COUNT             /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
} rs2_nn_status;
const char* rs2_nn_status_to_string(rs2_nn_status status);

/** \brief One output tensor of a Custom NN frame. Pointers stay valid while the frame is held. */
typedef struct rs2_nn_tensor
{
    const char* name;       /**< Output name from the model description; empty when the description is not available */
    rs2_nn_dtype dtype;     /**< Element type */
    int output_index;       /**< Index of the output in the model description */
    int rank;               /**< Number of dimensions in shape */
    const int* shape;       /**< Dimensions; the element count when the description is not available */
    const char* layout;     /**< Order of the dimensions after a leading N (e.g. "NHWC"); empty when not available */
    const void* data;       /**< Raw tensor data, dense in row-major order */
    unsigned int size;      /**< Size of data in bytes, without padding */
    float dequant_scale;    /**< The raw value divided by it gives the real value; 0 when not available */
} rs2_nn_tensor;

/** \brief Severity of the librealsense logger. */
typedef enum rs2_log_severity {
    RS2_LOG_SEVERITY_DEBUG, /**< Detailed information about ordinary operations */
    RS2_LOG_SEVERITY_INFO , /**< Terse information about ordinary operations */
    RS2_LOG_SEVERITY_WARN , /**< Indication of possible failure */
    RS2_LOG_SEVERITY_ERROR, /**< Indication of definite failure */
    RS2_LOG_SEVERITY_FATAL, /**< Indication of unrecoverable failure */
    RS2_LOG_SEVERITY_NONE , /**< No logging will occur */
    RS2_LOG_SEVERITY_COUNT, /**< Number of enumeration values. Not a valid input: intended to be used in for-loops. */
    RS2_LOG_SEVERITY_ALL = RS2_LOG_SEVERITY_DEBUG   /**< Include any/all log messages */
 } rs2_log_severity;
const char* rs2_log_severity_to_string(rs2_log_severity info);

/** \brief Specifies advanced interfaces (capabilities) objects may implement. */
// To add a new extension, append it at the end of this enum to preserve ordering.
typedef enum rs2_extension
{
    RS2_EXTENSION_UNKNOWN,
    RS2_EXTENSION_DEBUG,
    RS2_EXTENSION_INFO,
    RS2_EXTENSION_MOTION,
    RS2_EXTENSION_OPTIONS,
    RS2_EXTENSION_VIDEO,
    RS2_EXTENSION_ROI,
    RS2_EXTENSION_DEPTH_SENSOR,
    RS2_EXTENSION_VIDEO_FRAME,
    RS2_EXTENSION_MOTION_FRAME,
    RS2_EXTENSION_COMPOSITE_FRAME,
    RS2_EXTENSION_POINTS,
    RS2_EXTENSION_DEPTH_FRAME,
    RS2_EXTENSION_ADVANCED_MODE,
    RS2_EXTENSION_RECORD,
    RS2_EXTENSION_VIDEO_PROFILE,
    RS2_EXTENSION_PLAYBACK,
    RS2_EXTENSION_DEPTH_STEREO_SENSOR,
    RS2_EXTENSION_DISPARITY_FRAME,
    RS2_EXTENSION_MOTION_PROFILE,
    RS2_EXTENSION_POSE_FRAME,
    RS2_EXTENSION_POSE_PROFILE,
    RS2_EXTENSION_TM2,
    RS2_EXTENSION_SOFTWARE_DEVICE,
    RS2_EXTENSION_SOFTWARE_SENSOR,
    RS2_EXTENSION_DECIMATION_FILTER,
    RS2_EXTENSION_THRESHOLD_FILTER,
    RS2_EXTENSION_DISPARITY_FILTER,
    RS2_EXTENSION_SPATIAL_FILTER,
    RS2_EXTENSION_TEMPORAL_FILTER,
    RS2_EXTENSION_HOLE_FILLING_FILTER,
    RS2_EXTENSION_ZERO_ORDER_FILTER,
    RS2_EXTENSION_RECOMMENDED_FILTERS,
    RS2_EXTENSION_POSE,
    RS2_EXTENSION_POSE_SENSOR,
    RS2_EXTENSION_WHEEL_ODOMETER,
    RS2_EXTENSION_GLOBAL_TIMER,
    RS2_EXTENSION_UPDATABLE,
    RS2_EXTENSION_UPDATE_DEVICE,
    RS2_EXTENSION_L500_DEPTH_SENSOR,
    RS2_EXTENSION_TM2_SENSOR,
    RS2_EXTENSION_AUTO_CALIBRATED_DEVICE,
    RS2_EXTENSION_COLOR_SENSOR,
    RS2_EXTENSION_MOTION_SENSOR,
    RS2_EXTENSION_FISHEYE_SENSOR,
    RS2_EXTENSION_DEPTH_HUFFMAN_DECODER, // DEPRECATED
    RS2_EXTENSION_SERIALIZABLE,
    RS2_EXTENSION_FW_LOGGER,
    RS2_EXTENSION_AUTO_CALIBRATION_FILTER,
    RS2_EXTENSION_DEVICE_CALIBRATION,
    RS2_EXTENSION_CALIBRATED_SENSOR,
    RS2_EXTENSION_HDR_MERGE,
    RS2_EXTENSION_SEQUENCE_ID_FILTER,
    RS2_EXTENSION_MAX_USABLE_RANGE_SENSOR,
    RS2_EXTENSION_DEBUG_STREAM_SENSOR,
    RS2_EXTENSION_CALIBRATION_CHANGE_DEVICE,
    RS2_EXTENSION_ROTATION_FILTER,
    RS2_EXTENSION_SAFETY_SENSOR,
    RS2_EXTENSION_DEPTH_MAPPING_SENSOR,
    RS2_EXTENSION_LABELED_POINTS,
    RS2_EXTENSION_ETH_CONFIG,
    RS2_EXTENSION_SUPPORTED_EMBEDDED_FILTERS,
    RS2_EXTENSION_DECIMATION_EMBEDDED_FILTER,
    RS2_EXTENSION_TEMPORAL_EMBEDDED_FILTER,
    RS2_EXTENSION_CLOSE_RANGE_EMBEDDED_FILTER,
    RS2_EXTENSION_PERCEPTION_FRAME,
    RS2_EXTENSION_OBJECT_DETECTION_FRAME,
    RS2_EXTENSION_PERCEPTION_SENSOR,
    RS2_EXTENSION_PERCEPTION_PROFILE,
    RS2_EXTENSION_GPU_FRAME,
    RS2_EXTENSION_NN_LOADER,
    RS2_EXTENSION_COLORED_POINTS,
    RS2_EXTENSION_INTENT_DEVICE,
    RS2_EXTENSION_CUSTOM_NN_FRAME,
    RS2_EXTENSION_COUNT
} rs2_extension;
const char* rs2_extension_type_to_string(rs2_extension type);
const char* rs2_extension_to_string(rs2_extension type);

/** \brief Specifies types of different matchers */
typedef enum rs2_matchers
{
   RS2_MATCHER_DI,      //compare depth and ir based on frame number

   RS2_MATCHER_DI_C,    //compare depth and ir based on frame number,
                        //compare the pair of corresponding depth and ir with color based on closest timestamp

   RS2_MATCHER_DLR_C,   //compare depth, left and right ir based on frame number,
                        //compare the set of corresponding depth, left and right with color based on closest timestamp

   RS2_MATCHER_DLR,     //compare depth, left and right ir based on frame number

   RS2_MATCHER_DIC,     //compare depth, ir and confidence based on frame number

   RS2_MATCHER_DIC_C,    //compare depth, ir and confidence based on frame number,
                         //compare the set of corresponding depth, ir and confidence with color based on closest timestamp,

   RS2_MATCHER_DEFAULT, //the default matcher compare all the streams based on closest timestamp

   RS2_MATCHER_COUNT
} rs2_matchers;
const char* rs2_matchers_to_string(rs2_matchers stream);

typedef enum rs2_point_cloud_label
{
    RS2_POINT_CLOUD_LABEL_UNKNOWN,                  // No valid classification can be made for this point
    RS2_POINT_CLOUD_LABEL_UNDEFINED,                // NAN pixel
    RS2_POINT_CLOUD_LABEL_INVALID,                  // This point is discarded, i.e. outside of vertical FOV or too close
    RS2_POINT_CLOUD_LABEL_GROUND,                   // This point belongs to ground plane
    RS2_POINT_CLOUD_LABEL_NEAR_GROUND,              // This point is not on ground plane, but yet not part of a true obstacle
    RS2_POINT_CLOUD_LABEL_OVERHEAD,                 // This point belongs to something above robot's height, but below the ceiling height, 
                                                    // and not part of a true obstacle
    RS2_POINT_CLOUD_LABEL_ABOVE_CEILING_HEIGHT,     // This point belongs to something above the ceiling height
    RS2_POINT_CLOUD_LABEL_GAP,                      // This point belongs to a Gap Region
    RS2_POINT_CLOUD_LABEL_MASKED,                   // This point belongs to a Masked Region
    RS2_POINT_CLOUD_LABEL_CLIFF,                    // This point is part of a possible cliff
    RS2_POINT_CLOUD_LABEL_OBSTACLE,                 // This point is a potential obstacle
    RS2_POINT_CLOUD_LABEL_OBSTACLE_DANGER,          // This point is an actual obstacle inside the danger zone
    RS2_POINT_CLOUD_LABEL_OBSTACLE_WARNING,         // This point is an actual obstacle inside the warning zone
    RS2_POINT_CLOUD_LABEL_COUNT
} rs2_point_cloud_label;
const char* rs2_point_cloud_label_to_string(rs2_point_cloud_label label);

/** \brief The mask a RS2_STREAM_SEGMENTATION profile carries; used as its stream index */
typedef enum rs2_segmentation_output
{
    RS2_SEGMENTATION_OUTPUT_RGB_MASK,     /**< Labels on the color image of the source RGB camera */
    RS2_SEGMENTATION_OUTPUT_DEPTH_MASK,   /**< Labels on depth aligned to color */
    RS2_SEGMENTATION_OUTPUT_COUNT
} rs2_segmentation_output;
const char* rs2_segmentation_output_to_string(rs2_segmentation_output output);

/** \brief The value of a RS2_STREAM_SEGMENTATION pixel: one class, not a set of flags: n + 1 for the class whose RS2_SEGMENTATION_CLASS_* flag is bit n */
typedef enum rs2_segmentation_label
{
    RS2_SEGMENTATION_LABEL_NONE,     /**< No class */
    RS2_SEGMENTATION_LABEL_FLOOR,
    RS2_SEGMENTATION_LABEL_PERSON,
    RS2_SEGMENTATION_LABEL_FORKLIFT,
    RS2_SEGMENTATION_LABEL_COUNT
} rs2_segmentation_label;
const char* rs2_segmentation_label_to_string(rs2_segmentation_label label);

/** \brief State of an on-device pose tracker, see RS2_FRAME_METADATA_TRACKER_STATE */
typedef enum rs2_tracker_state
{
    RS2_TRACKER_STATE_UNSPECIFIED,              /**< Not reported, or a state this SDK does not know */
    RS2_TRACKER_STATE_INACTIVE,                 /**< Not tracking */
    RS2_TRACKER_STATE_DYNAMIC_INITIALIZATION,   /**< Initializing; the pose is not valid yet */
    RS2_TRACKER_STATE_RUNNING,                  /**< Tracking with all sensors */
    RS2_TRACKER_STATE_INERTIAL_ONLY,            /**< Only the orientation is tracked */
    RS2_TRACKER_STATE_COUNT
} rs2_tracker_state;
const char* rs2_tracker_state_to_string(rs2_tracker_state state);

/** \brief Error of an on-device pose tracker, see RS2_FRAME_METADATA_TRACKER_ERROR */
typedef enum rs2_tracker_error
{
    RS2_TRACKER_ERROR_NONE,     /**< No error */
    RS2_TRACKER_ERROR_VISION,   /**< No visual features in the last image: normal for fast motion or a blank wall */
    RS2_TRACKER_ERROR_SPEED,    /**< Faster motion than expected; the pose can be invalid */
    RS2_TRACKER_ERROR_OTHER,    /**< Internal error; stop and start the pose stream to recover */
    RS2_TRACKER_ERROR_COUNT
} rs2_tracker_error;
const char* rs2_tracker_error_to_string(rs2_tracker_error error);

/** \brief Confidence of an on-device pose tracker in a pose, the value of rs2_pose::tracker_confidence */
typedef enum rs2_tracker_confidence
{
    RS2_TRACKER_CONFIDENCE_FAILED,  /**< The pose is not valid */
    RS2_TRACKER_CONFIDENCE_LOW,     /**< Low confidence */
    RS2_TRACKER_CONFIDENCE_MEDIUM,  /**< Medium confidence */
    RS2_TRACKER_CONFIDENCE_HIGH,    /**< High confidence */
    RS2_TRACKER_CONFIDENCE_COUNT
} rs2_tracker_confidence;
const char* rs2_tracker_confidence_to_string(rs2_tracker_confidence confidence);

typedef enum rs2_calib_location
{
    RS2_CALIB_LOCATION_FIRST,
    RS2_CALIB_LOCATION_EEPROM = RS2_CALIB_LOCATION_FIRST,
    RS2_CALIB_LOCATION_FLASH,
    RS2_CALIB_LOCATION_RAM,
    RS2_CALIB_LOCATION_COUNT
} rs2_calib_location;
const char* rs2_calib_location_to_string(rs2_calib_location calib_location);

typedef enum rs2_embedded_filter_type
{
    RS2_EMBEDDED_FILTER_TYPE_FIRST,
    RS2_EMBEDDED_FILTER_TYPE_DECIMATION = RS2_EMBEDDED_FILTER_TYPE_FIRST,
    RS2_EMBEDDED_FILTER_TYPE_TEMPORAL,
    RS2_EMBEDDED_FILTER_TYPE_CLOSE_RANGE,
    RS2_EMBEDDED_FILTER_TYPE_COUNT
} rs2_embedded_filter_type;
const char* rs2_embedded_filter_type_to_string(rs2_embedded_filter_type embedded_filter);

typedef struct rs2_device_info rs2_device_info;
typedef struct rs2_device rs2_device;
typedef struct rs2_error rs2_error;
typedef struct rs2_log_message rs2_log_message;
typedef struct rs2_raw_data_buffer rs2_raw_data_buffer;
typedef struct rs2_frame rs2_frame;
typedef struct rs2_frame_queue rs2_frame_queue;
typedef struct rs2_pipeline rs2_pipeline;
typedef struct rs2_pipeline_profile rs2_pipeline_profile;
typedef struct rs2_config rs2_config;
typedef struct rs2_device_list rs2_device_list;
typedef struct rs2_stream_profile_list rs2_stream_profile_list;
typedef struct rs2_processing_block_list rs2_processing_block_list;
typedef struct rs2_stream_profile rs2_stream_profile;
typedef struct rs2_frame_callback rs2_frame_callback;
typedef struct rs2_log_callback rs2_log_callback;
typedef struct rs2_syncer rs2_syncer;
typedef struct rs2_device_serializer rs2_device_serializer;
typedef struct rs2_source rs2_source;
typedef struct rs2_processing_block rs2_processing_block;
typedef struct rs2_frame_processor_callback rs2_frame_processor_callback;
typedef struct rs2_playback_status_changed_callback rs2_playback_status_changed_callback;
typedef struct rs2_update_progress_callback rs2_update_progress_callback;
typedef struct rs2_context rs2_context;
typedef struct rs2_device_hub rs2_device_hub;
typedef struct rs2_sensor_list rs2_sensor_list;
typedef struct rs2_sensor rs2_sensor;
typedef struct rs2_embedded_filter rs2_embedded_filter;
typedef struct rs2_embedded_filter_list rs2_embedded_filter_list;
typedef struct rs2_options rs2_options;
typedef struct rs2_options_list rs2_options_list;
typedef struct rs2_composite_options_list rs2_composite_options_list;
typedef struct rs2_options_changed_callback rs2_options_changed_callback;
typedef struct rs2_composite_options_changed_callback rs2_composite_options_changed_callback;
typedef struct rs2_devices_changed_callback rs2_devices_changed_callback;
typedef struct rs2_notification rs2_notification;
typedef struct rs2_notifications_callback rs2_notifications_callback;
typedef struct rs2_firmware_log_message rs2_firmware_log_message;
typedef struct rs2_firmware_log_parsed_message rs2_firmware_log_parsed_message;
typedef struct rs2_firmware_log_parser rs2_firmware_log_parser;
typedef struct rs2_terminal_parser rs2_terminal_parser;
typedef void (*rs2_log_callback_ptr)(rs2_log_severity, rs2_log_message const *, void * arg);
typedef void (*rs2_notification_callback_ptr)(rs2_notification*, void*);
typedef void (*rs2_software_device_destruction_callback_ptr)(void*);
typedef void (*rs2_devices_changed_callback_ptr)(rs2_device_list*, rs2_device_list*, void*);
typedef void (*rs2_frame_callback_ptr)(rs2_frame*, void*);
typedef void (*rs2_frame_processor_callback_ptr)(rs2_frame*, rs2_source*, void*);
typedef void (*rs2_update_progress_callback_ptr)(const float, void*);
typedef void (*rs2_options_changed_callback_ptr)(const rs2_options_list *);
typedef void (*rs2_composite_options_changed_callback_ptr)(rs2_composite_options_list *);

typedef double      rs2_time_t;     /**< Timestamp format. units are milliseconds */
typedef long long   rs2_metadata_type; /**< Metadata attribute type is defined as 64 bit signed integer*/

rs2_error * rs2_create_error(const char* what, const char* name, const char* args, rs2_exception_type type);
rs2_exception_type rs2_get_librealsense_exception_type(const rs2_error* error);
const char* rs2_get_failed_function            (const rs2_error* error);
const char* rs2_get_failed_args                (const rs2_error* error);
const char* rs2_get_error_message              (const rs2_error* error);
void        rs2_free_error                     (rs2_error* error);


#ifdef __cplusplus
}
#endif
#endif
