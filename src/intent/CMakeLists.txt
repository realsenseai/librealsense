# License: Apache 2.0. See LICENSE file in root directory.
# Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

# The Intent wire contract is generated from the system architecture's dictionary; export.json pins its SHA-256
set( INTENT_CONTRACT "${CMAKE_CURRENT_LIST_DIR}/contract" )
file( READ "${INTENT_CONTRACT}/export.json" INTENT_MANIFEST )
string( REGEX MATCH "\"rs_intent_tlv.h\": \"([0-9a-f]+)\"" INTENT_MATCH "${INTENT_MANIFEST}" )
file( SHA256 "${INTENT_CONTRACT}/rs_intent_tlv.h" INTENT_HEADER_SHA256 )
if( NOT INTENT_HEADER_SHA256 STREQUAL CMAKE_MATCH_1 )
    message( FATAL_ERROR "${INTENT_CONTRACT}/rs_intent_tlv.h does not match export.json: export it from the dictionary, don't edit it" )
endif()
set_property( DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${INTENT_CONTRACT}/rs_intent_tlv.h" "${INTENT_CONTRACT}/export.json" )

target_sources( ${LRS_TARGET} PRIVATE "${INTENT_CONTRACT}/rs_intent_tlv.h" )
