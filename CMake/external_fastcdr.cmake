# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#
# Fetch and build FastCDR for ROS2 bag file read/write when building without DDS (with DDS, FastDDS brings it).
# Same version as FastDDS 2.14 bundles. Built here rather than with add_subdirectory, whose CMakeLists needs CMake 3.20.

set(FASTCDR_VERSION 2.2.7)
set(FASTCDR_SOURCE_DIR ${CMAKE_BINARY_DIR}/third-party/fastcdr-${FASTCDR_VERSION})
set(FASTCDR_BINARY_DIR ${CMAKE_BINARY_DIR}/third-party/fastcdr-build)

function(get_fastcdr_only)
    message(STATUS "Fetching fastcdr...")

    if(NOT EXISTS ${FASTCDR_SOURCE_DIR}/src/cpp/Cdr.cpp)
        find_package(Git REQUIRED)
        execute_process(
            COMMAND ${GIT_EXECUTABLE} clone --depth 1 --branch v${FASTCDR_VERSION}
                https://github.com/eProsima/Fast-CDR.git
                ${FASTCDR_SOURCE_DIR}
            RESULT_VARIABLE GIT_RESULT
        )
        if(NOT GIT_RESULT EQUAL 0)
            message(FATAL_ERROR "Failed to clone FastCDR repository")
        endif()
    endif()

    # config.h, with the values FastCDR's own CMake would put in it
    set(PROJECT_VERSION ${FASTCDR_VERSION})
    string(REPLACE "." ";" _version ${FASTCDR_VERSION})
    list(GET _version 0 PROJECT_VERSION_MAJOR)
    list(GET _version 1 PROJECT_VERSION_MINOR)
    list(GET _version 2 PROJECT_VERSION_PATCH)
    set(HAVE_CXX11 1)
    include(TestBigEndian)
    test_big_endian(FASTCDR_IS_BIG_ENDIAN_TARGET)
    include(CheckTypeSize)
    check_type_size("long double" FASTCDR_SIZEOF_LONG_DOUBLE LANGUAGE CXX)
    check_type_size("__float128" FASTCDR_FLOAT128 LANGUAGE CXX)
    if(HAVE_FASTCDR_FLOAT128)
        set(FASTCDR_HAVE_FLOAT128 1)
    else()
        set(FASTCDR_HAVE_FLOAT128 0)
    endif()
    configure_file(${FASTCDR_SOURCE_DIR}/include/fastcdr/config.h.in ${FASTCDR_BINARY_DIR}/include/fastcdr/config.h)

    set(_src ${FASTCDR_SOURCE_DIR}/src/cpp)
    add_library(fastcdr STATIC
        ${_src}/Cdr.cpp
        ${_src}/CdrSizeCalculator.cpp
        ${_src}/FastBuffer.cpp
        ${_src}/FastCdr.cpp
        ${_src}/exceptions/BadOptionalAccessException.cpp
        ${_src}/exceptions/BadParamException.cpp
        ${_src}/exceptions/Exception.cpp
        ${_src}/exceptions/LockedExternalAccessException.cpp
        ${_src}/exceptions/NotEnoughMemoryException.cpp
    )
    target_include_directories(fastcdr PUBLIC
        $<BUILD_INTERFACE:${FASTCDR_SOURCE_DIR}/include>
        $<BUILD_INTERFACE:${FASTCDR_BINARY_DIR}/include>
    )
    # No MSVC auto-link pragma for "libfastcdr-<ver>.lib": we link the target
    target_compile_definitions(fastcdr PUBLIC FASTCDR_NO_LIB)
    set_target_properties(fastcdr PROPERTIES FOLDER "3rd Party")
    disable_third_party_warnings(fastcdr)
    if(NOT BUILD_SHARED_LIBS)  # a static realsense2 needs it installed and exported with it
        install(TARGETS fastcdr EXPORT realsense2Targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    endif()

    message(STATUS "Fetching fastcdr... done")
endfunction()

get_fastcdr_only()
