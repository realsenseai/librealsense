// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/h/rs_nn.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace librealsense {
namespace nn {

// Host-to-device NN package protocol over SET/GET_HKR_CONFIG_TABLE (0xA6/0xA7).
// Tables come from the virtual-table range (0x0A00-0x0AFF). The device replies to the last chunk once the package is
// received, then validates, writes and activates it in the background; progress and result are read from NN_STATUS.
// Values below follow the draft FW interface spec and are expected to change until it is frozen.
constexpr uint16_t PACKAGE_TABLE_ID = 0x0A04;  // NN_MODEL
constexpr uint16_t STATUS_TABLE_ID = 0x0A07;   // NN_STATUS
constexpr uint16_t INFO_TABLE_ID = 0x0A06;     // NN_INFO
constexpr uint16_t TABLE_VERSION = 0x0100;
constexpr uint32_t RAM_REGION = 2;  // NN_STATUS and NN_INFO are read from RAM
constexpr int DETECTION_SLOT = 0;  // Object Detection weights
constexpr int CUSTOM_SLOT = 2;     // a custom network: code (the NN OEM library) + weights + metadata
constexpr float SENT_PROGRESS = 0.9f;  // reported once the package is sent; above it only while the device writes flash
constexpr std::chrono::milliseconds STATUS_POLL_INTERVAL( 100 );
constexpr std::chrono::seconds COMMIT_TIMEOUT( 60 );  // after the last chunk; measured worst case about 14 s

// param4 carries the chunk index in 16 bits, and tables carry a 16-byte header in front of the payload
constexpr size_t CHUNK_SIZE = 1000;
constexpr size_t MAX_CHUNKS = 1 << 16;
constexpr size_t TABLE_HEADER_SIZE = 16;
constexpr size_t MAX_FILE_SIZE = MAX_CHUNKS * CHUNK_SIZE - TABLE_HEADER_SIZE;

enum class upload_state : uint8_t
{
    idle,
    receiving,
    validating,
    decompressing,
    writing_flash,
    activating,
    done,
    error,
};

constexpr const char * BUSY_MESSAGE = "another upload is in progress on the device";
// The device may have been writing flash, so the slot's model may be gone
inline std::string incomplete_message( int slot )
{
    return std::string( "NN upload did not complete. The camera has no " )
         + ( slot == CUSTOM_SLOT ? "custom network" : "detection model" )
         + " until an upload succeeds. Wait a minute, then reconnect the camera and upload the model again";
}
constexpr const char * INTERRUPTED_MESSAGE = "NN upload failed: the transfer to the camera was interrupted. Its model is "
                                             "unchanged; upload the model again";
constexpr const char * INSTALLING_MESSAGE = "NN model install in progress";
inline bool is_busy( upload_state state ) { return state >= upload_state::receiving && state <= upload_state::activating; }

// NN_STATUS, little-endian, after the table header; readers ignore bytes beyond the fields they know
#pragma pack( push, 1 )
struct status
{
    uint16_t version;
    uint16_t size;
    upload_state state;
    uint8_t slot;
    uint8_t progress;  // 0-100% of the commit
    uint8_t model_state;  // whether the stored model would load; not used yet
    int32_t error;
    uint32_t upload_seq;  // incremented by the device on every chunk 0
    uint32_t bytes_received;
    uint32_t total_bytes;
    uint32_t elapsed_ms;
};
#pragma pack( pop )
static_assert( sizeof( status ) == 28, "unexpected NN_STATUS size" );

// NN_INFO block, little-endian, after the table header; the slot's stored metadata (JSON) follows it. Describes the model
// stored in the slot, which the next boot runs.
#pragma pack( push, 1 )
struct info
{
    uint16_t version;
    uint16_t size;
    uint8_t slot;
    uint8_t present;
    uint8_t model_state;
    uint8_t reserved;
    uint32_t generation;  // CRC-32 of the metadata
    uint32_t frame_size;
    uint32_t frame_height;
    uint32_t metadata_size;
};
#pragma pack( pop )
static_assert( sizeof( info ) == 24, "unexpected NN_INFO size" );

struct stored_model
{
    info block;
    std::string metadata;
};

// The 16-byte table header (with CRC-32 of the file) followed by the file, unchanged
std::vector< uint8_t > build_table( uint16_t table_id, const uint8_t * file, size_t size );

// The status from an NN_STATUS reply: header and CRC are checked
status parse_status( const std::vector< uint8_t > & reply );

// The stored model from an NN_INFO reply: header, CRC, sizes and the generation are checked
stored_model parse_info( const std::vector< uint8_t > & reply );

// param1 of a table write: 1 = flash, 2 = DDR
inline uint32_t target_param( rs2_nn_target target ) { return target == RS2_NN_TARGET_DDR ? 2 : 1; }

// param3: slot in bits 15:0, activate after store in bit 16
inline uint32_t slot_param( int slot, bool activate ) { return static_cast< uint16_t >( slot ) | ( activate ? 1u << 16 : 0 ); }

inline size_t chunk_count( size_t table_size ) { return ( table_size + CHUNK_SIZE - 1 ) / CHUNK_SIZE; }

// param4 of chunk i out of n: ( n - 1 ) << 16 | i
inline uint32_t chunk_param( size_t n_chunks, size_t i ) { return static_cast< uint32_t >( ( n_chunks - 1 ) << 16 | i ); }

// Slot 2 has its own wording for -5, -10 and -15
std::string error_message( int32_t code, int slot );

// The codes of FW built without the NN tables: invalid command, table id not valid, command not supported
constexpr int32_t INVALID_COMMAND = -1, TABLE_ID_NOT_VALID = -12, COMMAND_NOT_SUPPORTED = -19;
inline bool is_unsupported_firmware( int32_t code )
{
    return code == INVALID_COMMAND || code == TABLE_ID_NOT_VALID || code == COMMAND_NOT_SUPPORTED;
}

// A table's size with its header, from the header that starts its first chunk; 0 when the chunk is shorter than a header
size_t table_size( const std::vector< uint8_t > & first_chunk );

// Throws the library exception matching a device error code. FW without slot 2 refuses a slot-2 upload with -1.
// model_unchanged: the device refused before writing flash, so the stored model is kept.
[[noreturn]] void throw_error( int32_t code, int slot, bool model_unchanged );


// Custom NN frame, version 3 (D585): frame and payload headers in the first 64 bytes, then per tensor a header padded to
// 64 bytes and its data padded to 64 bytes. The CRC covers payload_size bytes after the frame header; zeros follow.
constexpr uint32_t CUSTOM_NN_MAGIC = 0x4E4E5543;  // "CUNN"
constexpr uint16_t CUSTOM_NN_VERSION = 0x0300;
constexpr size_t CUSTOM_NN_ALIGNMENT = 64;
constexpr uint8_t CUSTOM_NN_ERROR_FLAG = 0x01;

#pragma pack( push, 1 )
struct custom_nn_frame_header
{
    uint32_t magic;
    uint16_t version;
    uint8_t flags;
    uint32_t payload_size;
    uint32_t model_id;    // from the model's package, 0 when it has none
    uint32_t generation;  // CRC-32 of the model's metadata, 0 when none was loaded
    uint32_t crc32;
};

struct custom_nn_payload_header
{
    double timestamp_ms;       // capture time of the RGB frame the network ran on
    uint64_t frame_id;
    uint32_t source_frame_id;  // sequence number of that RGB frame
    uint8_t tensor_count;
    uint8_t status;            // rs2_nn_status
};

struct custom_nn_tensor_header
{
    uint8_t output_index;  // index in the model description's outputs
    uint8_t dtype;         // rs2_nn_dtype
    uint32_t byte_size;
};
#pragma pack( pop )
static_assert( sizeof( custom_nn_frame_header ) == 23, "unexpected Custom NN frame header size" );
static_assert( sizeof( custom_nn_payload_header ) == 22, "unexpected Custom NN payload header size" );
static_assert( sizeof( custom_nn_tensor_header ) == 6, "unexpected Custom NN tensor header size" );

struct custom_nn_tensor
{
    uint8_t output_index;
    rs2_nn_dtype dtype;
    size_t offset;  // of the data, from the start of the frame
    uint32_t size;
};

struct custom_nn_frame_layout
{
    custom_nn_frame_header header;
    custom_nn_payload_header payload;
    std::vector< custom_nn_tensor > tensors;  // empty when the frame has an error status
};

size_t dtype_size( rs2_nn_dtype dtype );

// Checks and locates the tensors of a Custom NN frame; throws invalid_value_exception saying what is wrong
custom_nn_frame_layout parse_custom_nn_frame( const uint8_t * data, size_t size );

// What a frame status means and what to do about it; empty for OK
const char * custom_nn_status_message( uint8_t status, uint32_t generation );

}  // namespace nn
}  // namespace librealsense
