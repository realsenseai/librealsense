# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
target_sources(${LRS_TARGET}
    PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/health-protocol.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-report.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-report.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/health-reader.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-reader.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/health-frame.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-frame.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/health-transport.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-monitor.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-monitor.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/health-sensor-interface.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-sensor.h"
        "${CMAKE_CURRENT_LIST_DIR}/health-sensor.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/hid-health-transport.h"
        "${CMAKE_CURRENT_LIST_DIR}/hid-health-transport.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/shared-imu-device.h"
        "${CMAKE_CURRENT_LIST_DIR}/shared-imu-device.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/gmsl-health-transport.h"
        "${CMAKE_CURRENT_LIST_DIR}/gmsl-health-transport.cpp"
)
