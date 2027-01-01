# Perception on D5x5 Cameras

D500 Pro cameras process depth on the camera itself and stream perception outputs, like occupancy grid and point clouds, instead of only raw depth.

## Table of Contents
* [Sensors](#sensors)
* [Depth Mapping](#depth-mapping)
  * [Streams](#streams)
    * [Point labels](#point-labels)
    * [Stream rules](#stream-rules)
  * [Options](#options)
  * [Depth mapping params](#depth-mapping-params)
    * [API](#api)
    * [How a write works](#how-a-write-works)
    * [Parameters](#parameters)
    * [Errors](#errors)
    * [Examples](#examples)
* [Object Detection](#object-detection)

## Sensors

All the perception streams are on one sensor:

| Sensor | Name | Extension | Streams |
| --- | --- | --- | --- |
| `rs2::perception_sensor` | `Perception` | `RS2_EXTENSION_PERCEPTION_SENSOR` | Object detection, occupancy grid, labeled point cloud, point cloud, segmentation mask |

D585S and D585 legacy (PID 0x0B6A) keep their own `rs2::depth_mapping_sensor` (`Depth Mapping Camera`, `RS2_EXTENSION_DEPTH_MAPPING_SENSOR`) for the occupancy grid and labeled point cloud; on D585 legacy the Perception sensor carries object detection only.

Getting the sensor:

```cpp
rs2::device dev = rs2::context().query_devices().front();
auto perception_sensor = dev.first< rs2::perception_sensor >();
```

```python
dev = rs.context().query_devices()[0]
perception_sensor = dev.first_perception_sensor()
```

A stream the camera's FW does not expose is not offered. The SDK logs a warning and the rest of the device works as usual.

Over USB and GMSL, `open()` on the Perception sensor while it is open or streaming adds streams, and `close( profiles )` removes only those; the other streams keep streaming.

## Depth Mapping

### Streams

The camera builds the depth mapping streams from its depth, and the RGB segmentation mask from color and depth. One depth mapping stream, or one mask, runs at a time. Object detection can run beside a depth mapping stream, but not beside the mask: the camera refuses Object Detection and Custom NN while the mask is open, and the mask while either of them is open.

| Stream | `rs2_stream` | Description |
| --- | --- | --- |
| Occupancy grid | `RS2_STREAM_OCCUPANCY` | 2D occupancy grid (-1 = unknown, 0 = free, 1 - 100 = occupancy probability) used for robot navigation, fully compatible with the Nav2 OccupancyGrid (`nav_msgs/msg/OccupancyGrid`). |
| Labeled point cloud | `RS2_STREAM_LABELED_POINT_CLOUD` | XYZ points, each with a label. See [Point labels](#point-labels). |
| Point cloud | `RS2_STREAM_POINT_CLOUD` | XYZ points (`RS2_FORMAT_XYZ32F`), at 640x480@30 or 1280x720@15, and at 640x360@30 on FW with `RS2_OPTION_POINT_CLOUD_SEGMENTATION`. |
| Segmentation mask | `RS2_STREAM_SEGMENTATION` | One class per pixel (`RS2_FORMAT_Y8`). See [Segmentation mask](#segmentation-mask). |

#### Segmentation mask

The mask lines up pixel for pixel with the color image of the RGB camera it is built from, at 640x360@15, over USB, and has the extrinsics of that color stream (Color 1 in dual RGB). Each pixel holds 0 for no class, or its `rs2_segmentation_class` + 1: 1 for floor, 2 for person, 3 for forklift. It comes from the camera's RGB-D segmentation model. `RS2_OPTION_SEGMENTATION_CLASS`, the only control, sets the classes, and each frame reports them in `RS2_FRAME_METADATA_SEGMENTATION_CLASSES`. `RS2_FRAME_METADATA_SEGMENTATION_MODE` is 1 (segmentation applied); `RS2_FRAME_METADATA_COLOR_FRAME_COUNTER` is the color frame it was built from.

The mask profiles are offered only on FW that can select the mask; frames whose size, profile or CRC don't match the opened profile are dropped.

```python
perception_sensor.set_option( rs.option.segmentation_class, 1 << int( rs.segmentation_class.floor ) )
cfg.enable_stream( rs.stream.segmentation, 640, 360, rs.format.y8, 15 )
```

#### Point labels

Each point in the labeled point cloud has one `rs2_point_cloud_label`. D5x5 cameras emit these labels:

| Label | Description |
| --- | --- |
| `RS2_POINT_CLOUD_LABEL_INVALID` | Discarded: no valid depth, too close, or outside the classified region |
| `RS2_POINT_CLOUD_LABEL_GROUND` | Part of the floor |
| `RS2_POINT_CLOUD_LABEL_CLIFF` | Below the floor |
| `RS2_POINT_CLOUD_LABEL_OVERHEAD` | Above the robot height |
| `RS2_POINT_CLOUD_LABEL_OBSTACLE` | A potential obstacle |
| `RS2_POINT_CLOUD_LABEL_MASKED` | A potential obstacle inside a masked region |

The other values of `rs2_point_cloud_label` are not used by D5x5 cameras.

#### Stream rules

* Object detection cannot start while dual RGB rectification is on.
* Over GMSL, infrared and the perception streams cannot stream together.
* While the camera runs Depth or Color for a Perception stream, that stream opens only at the profile the camera runs (see Active streams).
* The SDK does not check other combinations; the camera decides which ones it supports.

#### Active streams

`open( profiles )` on the Perception sensor waits up to 1.5 s for the camera to run the opened streams, and may return before it does (always on FW without GET_PROFILES); `close()` returns once the camera accepts the request, and the camera stops the streams shortly after. Over GMSL, closing the pose stream waits up to 3 s for the camera to stop its tracker. `get_camera_active_streams()` shows what the camera runs.

Opening Depth or Color at another profile than the one the camera runs for a Perception stream is accepted: the camera switches to it, and the Perception stream keeps running on it.

`sensor.get_camera_active_streams()` lists the streams the user opened (`get_active_streams()`) plus the streams of the sensor that the camera runs for a Perception stream, with the profile the camera reports. That is the Color for Object Detection and the Depth for the Mapping streams. The Viewer shows a dot by a module's toggle while the camera runs streams for it; its tooltip lists them.

FW without `GET_PROFILES` is used as before: `get_camera_active_streams()` lists only the streams the user opened, and a Depth or Color that runs only as a dependency is not listed.

### Options

| Option | Values | Description |
| --- | --- | --- |
| `RS2_OPTION_OCCUPANCY_GRID_SEGMENTATION` | 0 = off, 1 = on | When segmentation is enabled, the occupancy grid flow activates an RGB-D segmentation NN, refining the quality of the floor detection pixels and resulting in a more accurate occupancy grid. |
| `RS2_OPTION_LABELED_POINT_CLOUD_SEGMENTATION` | 0 = off, 1 = on | When segmentation is enabled, the labeled point cloud flow activates an RGB-D segmentation NN, refining the quality of the floor detection labeling. |
| `RS2_OPTION_POINT_CLOUD_SEGMENTATION` | 0 = off, 1 = on | Applies to the XYZ point cloud at 640x360@30 only: points the segmentation places on the floor although their depth is above it (depth noise) are set to 0,0,0. Floor points and objects stay. Such frames report `RS2_FRAME_METADATA_SEGMENTATION_MODE` and `RS2_FRAME_METADATA_SEGMENTATION_CLASSES`. The camera refuses this cloud together with Depth. |
| `RS2_OPTION_POINT_CLOUD_OCCLUSION_REMOVAL` | 0 = off, 1 = on | Clears the color of XYZRGB point cloud points the RGB camera cannot see. |
| `RS2_OPTION_SEGMENTATION_CLASS` | A mask of `1 << rs2_segmentation_class`: 1 = floor, 2 = person, 4 = forklift | The classes to segment, at least one. The range maximum holds every class the camera supports. |

These options can be set while only Object Detection streams, and are blocked while a Mapping stream (Occupancy Grid, Labeled PCL, Point Cloud or Segmentation) is open. Each option is listed only when the FW (and, over GMSL, the driver) publishes its control.

Each Perception option belongs to one stream: `rs2_get_option_stream( options, option )` (`get_option_stream()` in C++ / Python) returns it (`RS2_STREAM_ANY` for a sensor-level option), and the Viewer lists the option under that stream.

### Depth mapping params

The depth mapping params set how the occupancy grid and labeled point cloud are calculated, such as where the camera is mounted, the grid cell size and the height of the floor band. The camera keeps them in flash, so they survive a reboot. They need firmware 7.59.46744 or later.

#### API

| C | C++ / Python | Description |
| --- | --- | --- |
| `rs2_get_depth_mapping_params` | `get_depth_mapping_params()` | Returns all the params, as a JSON string |
| `rs2_set_depth_mapping_params` | `set_depth_mapping_params( json )` | Writes the params in the JSON string. Only the keys in the JSON change. |

```python
import json
import pyrealsense2 as rs

dev = rs.context().query_devices()[0]
perception_sensor = dev.first_perception_sensor()

# Read all the params
params = json.loads(perception_sensor.get_depth_mapping_params())

# Change one param; the camera keeps the rest
perception_sensor.set_depth_mapping_params('{"occupancy_grid_params": {"surface_height": 0.15}}')
```

#### How a write works

* **Partial update.** Send only the keys you want to change. The camera merges them into the params it already has and writes the result to flash. Values you do not send keep their current value, or their default if they were never set.
* **`camera_position` is mandatory on the first write.** It has no default. Until it is written once, any write without it fails with `MISSING_MANDATORY`. The minimal first write is `camera_position` with both `rotation` and `translation`; every other param keeps its default:
  ```json
  {"camera_position": {"rotation": [[0, 0, 1], [-1, 0, 0], [0, -1, 0]], "translation": [0, 0, 0.27]}}
  ```
  After that, any subset of keys can be written, down to a single key in its group, e.g. `{"planefit_params": {"enable": true}}`.
* **Checked as a whole.** Each write is checked on the merged result, the keys you send together with the values already on the camera. A write can therefore be rejected because of a key it did not send, e.g. enabling plane fit while the stored `guard_height` is wider than the stored search band. Send the related keys together to fix it.
* **Before the first write**, `get_depth_mapping_params()` returns the defaults and leaves out `camera_position`. To check whether a camera was configured, check whether `camera_position` is in the reply.
* **Synchronous.** `set_depth_mapping_params()` returns after the camera has validated the JSON and written it to flash (about 25 ms), and throws if the camera rejected it. A rejected JSON writes nothing.
* **Size limit.** The JSON must be 1 to 1016 bytes. Remove whitespace before sending, e.g. `json.dumps(params, separators=(",", ":"))` in Python.
* **Hardware reset** the camera after writing new params (`dev.hardware_reset()`), so it starts with them.

#### Parameters

The JSON has four groups. All keys are optional except `camera_position`, which is mandatory on the first write.

```json
{
    "camera_position": {
        "rotation": [[0.0, 0.0, 1.0],
                     [-1.0, 0.0, 0.0],
                     [0.0, -1.0, 0.0]],
        "translation": [0.0, 0.0, 0.27]
    },
    "occupancy_grid_params": {
        "grid_cell_size": 50,
        "cell_threshold_factor": 0.02,
        "polynomial_bias": 4.0,
        "surface_height": 0.05
    },
    "depth_mapping_params": {
        "enable_ray_casting": true,
        "ray_casting_threshold": 50,
        "enable_cliffs": false,
        "cliffs_threshold": 3,
        "cliffs_max_range": 2.5,
        "cliffs_min_drop": 0.05,
        "segmentation_merge_height": 0.2,
        "surface_height_slope": 0.0,
        "surface_height_slope_start": 1.0,
        "surface_height_max": 0.1
    },
    "planefit_params": {
        "enable": false,
        "hold_frames": 15,
        "fit_interval": 1,
        "search_angle": 60.0,
        "search_below": 0.4,
        "search_above": 0.4,
        "guard_height": 0.1,
        "guard_angle": 10.0,
        "fallback_widen": 0.5
    }
}
```

**`camera_position`** - the camera pose in the robot frame. A point `p_cam` in camera coordinates is `p_robot = rotation · p_cam + translation` in robot coordinates. Mandatory on the first write.

| Key | Type | Units | Range | Description |
| --- | --- | --- | --- | --- |
| `rotation` | float, 3x3 | - | any finite value | Camera to robot rigid-body transformation: rotation, row-major |
| `translation` | float, [3] | m | any finite value | Camera to robot rigid-body transformation: translation vector [x, y, z]. The Z value is the mounting height and is used to calculate the cell threshold. It is also the installation height that the plane-fit search band and `guard_height` are measured from. |

**`occupancy_grid_params`**

| Key | Type | Units | Default | Range | Description |
| --- | --- | --- | --- | --- | --- |
| `grid_cell_size` | integer | mm | 50 | 50 - 500, multiple of 10 | Edge size of one (square) grid cell |
| `cell_threshold_factor` | float | - | 0.02 | any finite value | Cell threshold calculation factor |
| `polynomial_bias` | float | - | 4.0 | any finite value | Cell threshold calculation bias |
| `surface_height` | float | m | 0.05 | 0.01 - 1.0 | Minimum height above the floor used for obstacle avoidance |

**`depth_mapping_params`**

| Key | Type | Units | Default | Range | Description |
| --- | --- | --- | --- | --- | --- |
| `enable_ray_casting` | bool | - | true | - | Enable ray casting |
| `ray_casting_threshold` | integer | - | 50 | 0 - 100 | Cell value that stops a visibility ray |
| `enable_cliffs` | bool | - | false | - | Enable cliff handling |
| `cliffs_threshold` | integer | points | 3 | 0 - 20 | Number of points needed to mark a cell as a cliff |
| `cliffs_max_range` | float | m | 2.5 | 0.0 - 10.0 | Maximum distance from the camera at which cliffs are calculated. 0 = no limit. |
| `cliffs_min_drop` | float | m | 0.05 | 0.0 - 0.5 | Minimum depth below the floor at which a point counts as a cliff candidate. Points closer to the floor are treated as ground noise. |
| `segmentation_merge_height` | float | m | 0.2 | 0.05 - 1.0 | Merge threshold between the depth based and the segmentation based floor height. Set it above `surface_height` and below the robot height. If equal to `surface_height`, segmentation adds no floor points. If outside these limits, the camera ignores it and uses twice `surface_height`, up to the robot height. |
| `surface_height_slope` | float | m/m | 0.0 | 0.0 - 0.1 | How much the floor band widens per meter of distance from the camera to the point |
| `surface_height_slope_start` | float | m | 1.0 | 0.0 - 10.0 | Distance from the camera where the floor band starts to widen |
| `surface_height_max` | float | m | 0.1 | 0.05 - 1.0 | Maximum height of the floor band |

**`planefit_params`** - plane-fit ground: fit the floor in the depth and classify points against the fitted floor instead of the floor from `camera_position`. Needs firmware 7.62.47636.19103 or later; older firmware rejects this group with `UNKNOWN_KEY`.

| Key | Type | Units | Default | Range | Description |
| --- | --- | --- | --- | --- | --- |
| `enable` | bool | - | false | - | Turn plane-fit ground on |
| `hold_frames` | integer | frames | 15 | 0 - 255 | How many frames the last fitted floor is kept when a frame has no valid fit |
| `fit_interval` | integer | frames | 1 | 1 - 10 | Fit the floor every N frames |
| `search_angle` | float | deg | 60.0 | 1 - 89 | Maximum tilt of the fitted floor from the mounting floor in `camera_position`, i.e. how far the fit may correct the configured tilt. Walls are already kept out by a fixed 20° cone around up (the IMU's up, or `camera_position`'s without a fresh IMU), so without the IMU values above 20 add nothing. |
| `search_below` | float | m | 0.4 | 0.05 - 2.0 | Search band below the installation height (`camera_position` Z): only points and planes up to this distance closer to the camera are used for the fit, so e.g. a table top is left out. The band's lower edge stops at 0.05 m from the camera. |
| `search_above` | float | m | 0.4 | 0.05 - 2.0 | Search band above the installation height (`camera_position` Z): only points and planes up to this distance farther from the camera are used for the fit |
| `guard_height` | float | m | 0.1 | 0.0 - 1.0 | A fitted plane farther than this from the reference height is not used, e.g. a table or a platform. 0 = off. The reference is the installation height until the floor height is learned (30 fits), then the learned height. Must fit within the search band, see below. |
| `guard_angle` | float | deg | 10.0 | 0 - 45 | A fitted plane tilted more than this from the floor learned so far (turned by the IMU's up) is not used, e.g. a ramp. 0 = off. Only applies with a fresh IMU and after the floor is learned (30 fits). Must fit within the search angle, see below. |
| `fallback_widen` | float | deg | 0.5 | 0 - 5 | How much the floor band widens with distance when there is no fresh fit and the held plane or the IMU floor is used instead. Covers the possible tilt error of that floor. 0 = none. |

A guard must fit within its search; a write that breaks one of these rules fails with `OUT_OF_RANGE` and writes nothing:

* `guard_height` (when not 0) must be at most `search_above`, and at most the band below the installation height: the smaller of `search_below` and `camera_position` Z minus 0.05 m. On a camera mounted at 0.27 m, for example, `guard_height` can be at most 0.22 m, so the full range up to 1.0 m is only available from a 1.05 m mounting height.
* `guard_angle` (when not 0) must be at most `search_angle`, and at most 20°, the fixed cone around up.

These rules are checked only while `enable` is on. With plane fit off, any in-range values are written; they are checked when `enable` is turned on, so that write fails if the stored guards do not fit.

A bool can be written as `true` / `false` or `1` / `0`. Floats are checked as float32, the type stored in flash. NaN and infinite values are always rejected.

#### Errors

When the camera rejects a write, the error message includes the camera's error code and reason, for example:

```
Failed to set depth mapping params: OUT_OF_RANGE: occupancy_grid_params.grid_cell_size: 40 out of range [50, 500]
```

| Code | Cause | C++ exception |
| --- | --- | --- |
| `PARSE_ERROR` | The string is not valid JSON | `rs2::invalid_value_error` |
| `UNKNOWN_KEY` | A key the camera does not know | `rs2::invalid_value_error` |
| `WRONG_TYPE` | A value of the wrong type, e.g. a fraction for an integer | `rs2::invalid_value_error` |
| `OUT_OF_RANGE` | A value outside its range, or a plane-fit guard that does not fit within its search | `rs2::invalid_value_error` |
| `MISSING_MANDATORY` | First write without `camera_position` | `rs2::invalid_value_error` |
| `UNSUPPORTED_VERSION`, `BAD_LENGTH`, `CRC_MISMATCH` | The data got corrupted on the way to the camera | `rs2::error` |
| `FLASH_ERROR` | Writing to flash failed | `rs2::error` |

A JSON that is empty or longer than 1016 bytes is rejected by the SDK before it is sent, with `rs2::invalid_value_error`. In Python, all of these are raised as `RuntimeError`.

#### Examples

Python examples in [wrappers/python/examples](../wrappers/python/examples):

* [d5x5_get_depth_mapping_params.py](../wrappers/python/examples/d5x5_get_depth_mapping_params.py) - prints the camera's params
* [d5x5_set_depth_mapping_params.py](../wrappers/python/examples/d5x5_set_depth_mapping_params.py) - writes the params from a JSON file, [d5x5_depth_mapping_params.json](../wrappers/python/examples/d5x5_depth_mapping_params.json) by default

## Object Detection

The perception sensor streams object detection frames (`rs2::object_detection_frame`).
