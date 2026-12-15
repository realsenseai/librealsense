
# Topic List

The various topics are arranged hierarchically:

* `realsense/`
    * `device-info` — [device discovery](../../../doc/discovery.md) ([flexible](flexible/))
    * `<model>_<serial-number>/` — topic root per device in [device-info](../../../doc/discovery.md) (all in [flexible](flexible/) format)
        * `notification` — [server notifications, responses, etc.](../../../doc/notifications.md)
        * `control` — [client requests to server](../../../doc/control.md)
        * `metadata` — [optional stream information](../../../doc/metadata.md)
* `rt/realsense/` — ROS2-compatible [streams](../../../doc/streaming.md)
    * `<model>_<serial-number>_<stream-name>` — [Image](https://github.com/ros2/common_interfaces/blob/rolling/sensor_msgs/msg/Image.msg)/[Imu](https://github.com/ros2/common_interfaces/blob/rolling/sensor_msgs/msg/Imu.msg) stream supported by the device (e.g., Depth, Infrared, Color, Gyro, etc.)

# Interface Definition Files

The code for each message type in this directory is generated from IDL files if the message format is defined by RealDDS.

For [ROS](#ros2), the IDLs are available in the `/opt/ros/<distro>/share/` installation folder.

# Generation

A utility from FastDDS called [FastDDSGen](https://fast-dds.docs.eprosima.com/en/latest/fastddsgen/introduction/introduction.html#fastddsgen-intro) is required to convert the [IDL](https://fast-dds.docs.eprosima.com/en/latest/fastddsgen/dataTypes/dataTypes.html) files to the headers that're needed.
The generator version must match the FastDDS version (see `CMake/external_fastdds.cmake`); the current code was generated with FastDDSGen v3.3.3, which matches FastDDS 2.14.

1. Build FastDDSGen (requires Java 11+):

    ```zsh
    git clone --branch v3.3.3 --recurse-submodules https://github.com/eProsima/Fast-DDS-Gen.git
    cd Fast-DDS-Gen && ./gradlew assemble    # produces share/fastddsgen/java/fastddsgen.jar
    ```

2. Generate, from `third-party/realdds/include/realdds/topics/` (on Windows, add `-ppPath <path to cl.exe>` as the C preprocessor):

    ```zsh
    FDDSGEN="java -jar <Fast-DDS-Gen>/share/fastddsgen/java/fastddsgen.jar -replace"
    (cd flexible && $FDDSGEN -cs -typeobject -d out flexible.idl)
    (cd blob && $FDDSGEN -cs -d out blob.idl)
    # ROS2 types, from the Humble IDLs (see ROS2 below), in the IDL root folder:
    $FDDSGEN -typeros2 -cs -typeobject -I . -d out std_msgs/msg/String.idl
    for idl in builtin_interfaces/msg/Time geometry_msgs/msg/{Quaternion,Transform,TransformStamped,Vector3} \
               sensor_msgs/msg/{CameraInfo,CompressedImage,Image,Imu,PointCloud2,PointField,RegionOfInterest} std_msgs/msg/Header tf2_msgs/msg/TFMessage \
               rcl_interfaces/msg/{FloatingPointRange,IntegerRange,ListParametersResult,Parameter,ParameterDescriptor,ParameterEvent,ParameterType,ParameterValue,SetParametersResult} \
               rcl_interfaces/srv/{DescribeParameters,GetParameters,ListParameters,SetParameters} \
               rmw_dds_common/msg/{Gid,NodeEntitiesInfo,ParticipantEntitiesInfo}
    do $FDDSGEN -typeros2 -cs -I . -d out $idl.idl
    done
    ```

    Only `flexible` and `String` carry TypeObjects (`-typeobject`), matching what older realdds (FastDDS 2.10) peers send: the other ROS types (`Image`, `Imu`, etc.) must not, or their discovery messages grow over the 1470 bytes librealsense sends and cameras ignore them.

3. Place the output: each `.cxx` goes to `src/topics/` (under the same `ros2/<package>/<msg|srv>/` subfolder for ROS2 types) renamed to `.cpp`, together with the `*TypeObject.h` and `*CdrAux.hpp/.ipp` files; the other headers go to `include/realdds/topics/` next to the IDL (`ros2/<package>/<msg|srv>/` for ROS2 types). Delete any previously generated file that is no longer generated.
    `CameraInfo`, `PointCloud2`, `PointField`, `RegionOfInterest`, `Transform`, `TransformStamped` and `TFMessage` are used only by the bag-file code, not over DDS: keep only their type `.h`/`.cpp` and `CdrAux` files, not their `PubSubTypes`.
    The bag-file code also compiles the ROS2 type `.cpp` files it uses into librealsense when building without DDS (see `src/media/CMakeLists.txt`).

4. After generating, apply these hand edits:
    * Replace the eProsima license block at the top of every file with LibRealSense's `License: Apache 2.0` line and the file's existing `Copyright(c)` line (`2026 RealSense, Inc.` for new files)
    * `#include "..."` of generated files: `#include <realdds/topics/...>` for public headers (e.g., `#include "flexible.h"` changed to `#include <realdds/topics/flexible/flexible.h>`), a relative path for files in `src/`
    * Replace tabs with spaces (`fastddsgen` emits a few in `*PubSubTypes.cpp`; the PR source check rejects tabs)
    * In `StringTypeObject.cpp`, fix the `@verbatim` annotation code `fastddsgen` gets wrong: `_d(TK_None)` → `_d(TK_NONE)`, and `from_string(""..."")` → `from_string("...")`
    * In `flexibleTypeObject.cpp`, set the enum back to its old unqualified name, `type_name("flexible_data_format")`: older realdds peers and camera FW compare the `flexible` struct's TypeObject, which refers to the enum by a hash that includes its name, so without it `flexible` topics don't match (the struct names themselves, e.g. `flexible` or `String`, may change: FastDDS ignores top-level struct type names when matching, and only names referenced by hash matter)

# ROS2

All the ROS2 topics are under `ros2/`. The IDLs are not part of this repo and the source code was pre-generated then modified appropriately.

The per-distro (including rolling) source message (`.msg`) files can be found in:
>https://github.com/ros2/common_interfaces

The `.msg` files can be converted to `.idl` with [rosidl](https://docs.ros.org/en/rolling/Concepts/About-Internal-Interfaces.html#the-rosidl-repository) and then `fastddsgen` can be used to generate source code, similar to what was detailed above. This was all done offline and is not part of the build.
Note - when generating ROS2 compatible topics using `fastddsgen` the flag `-typeros2` should be used to follow ROS2 topic naming convention.
The current code uses the Humble IDLs, found under `share/<package>/` in the `ros-humble-<package>` debians (e.g., `ros-humble-sensor-msgs`). `rmw_dds_common/msg/Gid.idl` needs an include guard and `uint8 data[24]` instead of its `uint8__24` typedef for `fastddsgen` to parse it.

Because there is an interest in keeping our topics ROS-compatible (i.e., so that ROS applications can pick up on and read them), this requires specific topic naming conventions and formats. We try to use ROS-compatible formats, encodings, and names where possible. Right now this is done only partially: ROS2 can read certain topics, and control the camera, but advanced features like calibrations are not available through native ROS yet.
