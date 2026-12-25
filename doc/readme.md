## Useful Links
* White papers and further documents are available at: [realsense-downloads](https://dev.realsenseai.com/docs/docs-get-started)
* [GitHub Discussions](https://github.com/realsenseai/librealsense/discussions) - Community Q&A and other useful content
* [Support Site](https://realsenseai.com/support) - Contains content and web ticket capability for 1:1 interaction
* [RealSense Stereoscopic Depth Cameras](https://arxiv.org/abs/1705.05548) - A technical paper describing the D400 series and others in detail. Includes theoretical background, performance expectations, post-processing suggestions, etc.  

## librealsense Wiki
* [API How-To](https://github.com/realsenseai/librealsense/wiki/API-How-To) - List ot questions and answers related to the camera API
* [Troubleshooting Q&A](https://github.com/realsenseai/librealsense/wiki/Troubleshooting-Q&A) - List of questions and answers related to camera setup
* [Build Configuration](https://github.com/realsenseai/librealsense/wiki/Build-Configuration) - List of supported CMake flags
* [Projection In RealSense SDK 2.0](https://github.com/realsenseai/librealsense/wiki/Projection-in-RealSense-SDK-2.0) - A comprehensive document on Projection, Deprojection, and related helper processing-blocks the SDK provides

## Documentation

* [Depth from Stereo](depth-from-stereo.md) - Tutorial introducing users to depth from stereo technology 
* [API Architecture](api_arch.md) - Overview of the high-level concepts
* [C API](../include/librealsense2) - With doxygen-style API comments
  * [Latest Doxygen Output](https://realsenseai.github.io/librealsense/doxygen/annotated.html)
  * To build documentation locally from sources, on Ubuntu run the following commands:
    * `sudo apt-get install doxygen`
    * `cd doc/doxygen`
    * `doxygen doxyfile`
  * Please also refer to [API How-To](https://github.com/realsenseai/librealsense/wiki/API-How-To) for further doc how to use the APIs
* [Frame Management](frame_lifetime.md) - Frame Memory Management, Threading Model and Synchronization
* [Frame Metadata](frame_metadata.md) - Support for frame-metadata attributes
* [Post-Processing Filters](post-processing-filters.md) - Post-acquisition Depth enhancement techniques
* [Getting Started](stepbystep/getting_started_with_openCV.md) - Getting started with OpenCV
* [Error Handling](error_handling.md) - Documents librealsense error handling policy
* Device specific topics:
  * [D400 series cameras](https://realsenseai.com/stereo-depth-cameras/) - Camera specifications
  * [D400 Advanced Mode](rs400/rs400_advanced_mode.md) - Overview of the Advanced Mode APIs
  * [D401 GMSL Dual-RGB and ISP color](rs400/d401_dual_rgb_gmsl.md) - Using the D401 GMSL raw dual-RGB and legacy ISP color modes (SDK and Viewer)
  * [D400 cameras with Raspberry Pi](./RaspberryPi3.md) - Example of low-end system without USB3 interface
  * [D400 cameras on **rooted** Android devices](./android.md) - Instructions of how to build the RealSense SDK for Android OS.
  * [D435i depth camera with IMU](./d435i.md) - An introduction to the D435i depth camera and it's IMU
  * [Perception on D5x5 cameras](./perception.md) - Depth mapping streams and params, and object detection
  * [Global Intent](./intent.md) - Declaring the streams and control values an application will use on an intent capable device (D585, D535): the JSON, field by field, with examples
* [Record and Playback](./record-and-playback.md) - SDK Record and Playback functionality using `.db3` (ROS2 rosbag2) file format
* [Record and Playback (Legacy ROS1)](./record-and-playback-legacy-ros1.md) - Legacy documentation for the ROS1 `.bag` file format
