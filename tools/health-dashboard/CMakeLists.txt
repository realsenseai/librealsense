# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
cmake_minimum_required(VERSION 3.10)

project( rs-health-dashboard )

add_executable( ${PROJECT_NAME}
    rs-health-dashboard.cpp
    dashboard.cpp
    dashboard.h
    health-history.cpp
    health-history.h
    terminal.cpp
    terminal.h
)
set_property( TARGET ${PROJECT_NAME} PROPERTY CXX_STANDARD 11 )
target_link_libraries( ${PROJECT_NAME} ${DEPENDENCIES} tclap )
if( MSVC )
    target_compile_options( ${PROJECT_NAME} PRIVATE /utf-8 )  # box-drawing characters in the source
endif()
set_target_properties( ${PROJECT_NAME} PROPERTIES FOLDER Tools )

using_easyloggingpp( ${PROJECT_NAME} SHARED )

install( TARGETS ${PROJECT_NAME} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} )
