// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/platform/uvc-device.h>
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <ks.h>
#include <ksmedia.h>
#include <atlcomcli.h>
#include <array>
#include <cstring>

namespace librealsense {
namespace platform {

using wmf_metadata_buffer = std::array< uint8_t, 255 >;

#pragma pack( push, 1 )
struct wmf_metadata_blob
{
    uint32_t timestamp;
    uint8_t source_clock[6];
    uint8_t reserved[6];
};
struct wmf_metadata_header
{
    KSCAMERA_METADATA_ITEMHEADER header;
    wmf_metadata_blob blobs[2];
};
#pragma pack( pop )

// CaptureMetadata and RAWSTREAM are optional even while a compressed pin is streaming.
// Never throw across IMFSourceReaderCallback when either attribute is absent. Copy into
// caller-owned storage before releasing the metadata buffer, without editing the sample.
inline bool try_read_metadata( IMFSample * sample, wmf_metadata_buffer & storage,
                               uint8_t & metadata_size )
{
    metadata_size = 0;
    if( ! sample )
        return false;
    CComPtr< IUnknown > unknown;
    CComPtr< IMFAttributes > attributes;
    CComPtr< IMFMediaBuffer > buffer;
    if( FAILED( sample->GetUnknown( MFSampleExtension_CaptureMetadata, IID_PPV_ARGS( &unknown ) ) ) || ! unknown
        || FAILED( unknown->QueryInterface( IID_PPV_ARGS( &attributes ) ) ) || ! attributes
        || FAILED( attributes->GetUnknown( MF_CAPTURE_METADATA_FRAME_RAWSTREAM,
                                           IID_PPV_ARGS( &buffer ) ) ) || ! buffer )
        return false;

    BYTE * data = nullptr;
    DWORD capacity = 0, length = 0;
    if( FAILED( buffer->Lock( &data, &capacity, &length ) ) )
        return false;
    struct unlock_on_exit
    {
        IMFMediaBuffer * buffer;
        ~unlock_on_exit() { buffer->Unlock(); }
    } unlock{ buffer };
    if( ! data || length > capacity || length < sizeof( wmf_metadata_header ) )
        return false;

    wmf_metadata_header header;
    std::memcpy( &header, data, sizeof( header ) );
    if( header.header.MetadataId != MetadataId_UsbVideoHeader
        || header.header.Size < sizeof( header ) || header.header.Size > length )
        return false;
    auto const payload = header.header.Size - sizeof( header );
    if( payload > storage.size() - sizeof( uvc_header ) )
        return false;

    uvc_header restored{};
    // Preserve the existing Windows metadata layout consumed by the SDK readers.
    restored.length = static_cast< uint8_t >( payload );
    restored.timestamp = header.blobs[0].timestamp;
    std::memcpy( restored.source_clock, header.blobs[0].source_clock,
                 sizeof( restored.source_clock ) );
    std::memcpy( storage.data(), &restored, sizeof( restored ) );
    std::memcpy( storage.data() + sizeof( restored ), data + sizeof( header ), payload );
    metadata_size = static_cast< uint8_t >( sizeof( restored ) + payload );
    return true;
}

// Preserve the current sample before another asynchronous read can recycle its metadata.
inline HRESULT read_next_sample_preserving_metadata( IMFSourceReader * reader, DWORD stream,
                                                     IMFSample * current,
                                                     wmf_metadata_buffer & storage,
                                                     uint8_t & metadata_size )
{
    try_read_metadata( current, storage, metadata_size );
    return reader->ReadSample( stream, 0, nullptr, nullptr, nullptr, nullptr );
}

}  // namespace platform
}  // namespace librealsense
