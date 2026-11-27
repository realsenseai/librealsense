// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
//#test:donotrun:!windows
//#cmake:custom-main

#ifdef _WIN32
#include <src/mf/mf-metadata.h>
#include <iostream>
#include <stdexcept>
#include <vector>

#pragma comment( lib, "mfplat.lib" )
#pragma comment( lib, "mfuuid.lib" )
#pragma comment( lib, "ole32.lib" )

#ifdef MF_METADATA_BASELINE
#include "before-mf-metadata.h"
#endif

using namespace librealsense::platform;
namespace {
int checks = 0;
void require( bool condition, const char * message )
{
    ++checks;
    if( ! condition ) throw std::runtime_error( message );
}
class tracked_buffer : public IMFMediaBuffer
{
    LONG refs = 1;
public:
    std::vector< uint8_t > data;
    DWORD reported;
    HRESULT lock_result = S_OK;
    int locks = 0, unlocks = 0;
    explicit tracked_buffer( std::vector< uint8_t > bytes )
        : data( std::move( bytes ) ), reported( static_cast< DWORD >( data.size() ) ) {}
    STDMETHODIMP QueryInterface( REFIID id, void ** out ) override
    {
        if( ! out ) return E_POINTER;
        *out = nullptr;
        if( id != __uuidof( IUnknown ) && id != __uuidof( IMFMediaBuffer ) ) return E_NOINTERFACE;
        *out = static_cast< IMFMediaBuffer * >( this ); AddRef(); return S_OK;
    }
    STDMETHODIMP_( ULONG ) AddRef() override { return InterlockedIncrement( &refs ); }
    STDMETHODIMP_( ULONG ) Release() override
    {
        auto n = InterlockedDecrement( &refs ); if( ! n ) delete this; return n;
    }
    STDMETHODIMP Lock( BYTE ** p, DWORD * capacity, DWORD * length ) override
    {
        ++locks;
        if( FAILED( lock_result ) ) return lock_result;
        *p = data.data(); *capacity = static_cast< DWORD >( data.size() ); *length = reported;
        return S_OK;
    }
    STDMETHODIMP Unlock() override { ++unlocks; return S_OK; }
    STDMETHODIMP GetCurrentLength( DWORD * n ) override { *n = reported; return S_OK; }
    STDMETHODIMP SetCurrentLength( DWORD n ) override { reported = n; return S_OK; }
    STDMETHODIMP GetMaxLength( DWORD * n ) override { *n = static_cast< DWORD >( data.size() ); return S_OK; }
};
std::vector< uint8_t > bytes( size_t payload )
{
    wmf_metadata_header header{};
    header.header.MetadataId = MetadataId_UsbVideoHeader;
    header.header.Size = static_cast< ULONG >( sizeof( header ) + payload );
    header.blobs[0].timestamp = 0x12345678;
    for( size_t i = 0; i < 6; ++i ) header.blobs[0].source_clock[i] = static_cast< uint8_t >( i + 1 );
    std::vector< uint8_t > data( sizeof( header ) + payload );
    std::memcpy( data.data(), &header, sizeof( header ) );
    for( size_t i = 0; i < payload; ++i ) data[sizeof( header ) + i] = static_cast< uint8_t >( i );
    return data;
}
CComPtr< IMFSample > sample( IMFMediaBuffer * buffer, bool with_container = true )
{
    CComPtr< IMFSample > result; require( SUCCEEDED( MFCreateSample( &result ) ), "MFCreateSample" );
    if( with_container )
    {
        CComPtr< IMFAttributes > attributes;
        require( SUCCEEDED( MFCreateAttributes( &attributes, 1 ) ), "MFCreateAttributes" );
        if( buffer ) require( SUCCEEDED( attributes->SetUnknown( MF_CAPTURE_METADATA_FRAME_RAWSTREAM, buffer ) ), "Set raw metadata" );
        require( SUCCEEDED( result->SetUnknown( MFSampleExtension_CaptureMetadata, attributes ) ), "Set metadata container" );
    }
    return result;
}
bool parse( IMFSample * input, wmf_metadata_buffer & output, uint8_t & size )
{
#ifdef MF_METADATA_BASELINE
    uint8_t * ptr = nullptr;
    bool result = baseline_try_read_metadata( input, size, &ptr );
    if( result ) std::memcpy( output.data(), ptr, size );
    return result;
#else
    return try_read_metadata( input, output, size );
#endif
}
void missing_raw()
{
    auto frame = sample( nullptr ); wmf_metadata_buffer output{}; uint8_t size = 200;
    require( ! parse( frame, output, size ), "Absent RAWSTREAM must be nonfatal" );
    require( size == 0, "Absent RAWSTREAM clears metadata size" );
}
void missing_container()
{
    auto frame = sample( nullptr, false ); wmf_metadata_buffer output{}; uint8_t size = 200;
    require( ! parse( frame, output, size ) && size == 0, "Absent CaptureMetadata is optional" );
}
void valid_copy()
{
    auto original = bytes( 32 ); CComPtr< tracked_buffer > buffer; buffer.Attach( new tracked_buffer( original ) );
    auto frame = sample( buffer ); wmf_metadata_buffer output{}; uint8_t size = 0;
    require( parse( frame, output, size ), "Valid metadata" );
    require( size == sizeof( uvc_header ) + 32, "Metadata size" );
    uvc_header header; std::memcpy( &header, output.data(), sizeof( header ) );
    require( header.timestamp == 0x12345678 && header.length == 32, "Preserve header contract" );
    for( size_t i = 0; i < 6; ++i ) require( header.source_clock[i] == i + 1, "Source clock" );
    for( size_t i = 0; i < 32; ++i ) require( output[sizeof( header ) + i] == i, "Vendor metadata" );
    require( buffer->data == original, "Never edit MF-owned metadata" );
    require( buffer->locks == 1 && buffer->unlocks == 1, "Balance Lock/Unlock" );
}
void malformed()
{
    for( int variant = 0; variant < 4; ++variant )
    {
        auto data = bytes( 32 );
        auto * header = reinterpret_cast< wmf_metadata_header * >( data.data() );
        if( variant == 0 ) header->header.Size = 8;
        if( variant == 1 ) header->header.Size = 1000;
        if( variant == 2 ) header->header.MetadataId = 0xffffffff;
        if( variant == 3 ) data.resize( 8 );
        CComPtr< tracked_buffer > buffer; buffer.Attach( new tracked_buffer( data ) );
        auto frame = sample( buffer ); wmf_metadata_buffer output{}; uint8_t size = 99;
        require( ! parse( frame, output, size ) && size == 0, "Reject malformed header" );
        require( buffer->unlocks == 1, "Malformed buffer unlocked" );
    }
}
void payload_limit()
{
    for( size_t payload : { size_t( 243 ), size_t( 244 ) } )
    {
        CComPtr< tracked_buffer > buffer; buffer.Attach( new tracked_buffer( bytes( payload ) ) );
        auto frame = sample( buffer ); wmf_metadata_buffer output{}; uint8_t size = 0;
        require( parse( frame, output, size ) == ( payload == 243 ), "255-byte output boundary" );
        require( size == ( payload == 243 ? 255 : 0 ), "No length truncation" );
        require( buffer->unlocks == 1, "Boundary buffer unlocked" );
    }
}
void lock_failure()
{
    CComPtr< tracked_buffer > buffer; buffer.Attach( new tracked_buffer( bytes( 32 ) ) ); buffer->lock_result = E_FAIL;
    auto frame = sample( buffer ); wmf_metadata_buffer output{}; uint8_t size = 0;
    require( ! parse( frame, output, size ), "Failed Lock is nonfatal" );
    require( buffer->unlocks == 0, "Do not unlock a failed Lock" );
}
void invalid_capacity()
{
    CComPtr< tracked_buffer > buffer; buffer.Attach( new tracked_buffer( bytes( 32 ) ) ); buffer->reported = 10000;
    auto frame = sample( buffer ); wmf_metadata_buffer output{}; uint8_t size = 0;
    require( ! parse( frame, output, size ), "Reject length above capacity" );
    require( buffer->unlocks == 1, "Invalid length buffer unlocked" );
}
}
int main( int argc, char ** argv )
{
    int result = 0;
    auto co = CoInitializeEx( nullptr, COINIT_MULTITHREADED );
    if( FAILED( co ) || FAILED( MFStartup( MF_VERSION, MFSTARTUP_LITE ) ) ) return 2;
    try
    {
        missing_raw();
        if( argc == 1 ) { missing_container(); valid_copy(); malformed(); payload_limit(); lock_failure(); invalid_capacity(); }
        std::cout << "MF metadata regression PASS: " << checks << " checks\n";
    }
    catch( std::exception const & error ) { std::cerr << "MF metadata regression FAIL: " << error.what() << '\n'; result = 1; }
    MFShutdown(); CoUninitialize(); return result;
}
#else
int main() { return 0; }
#endif
