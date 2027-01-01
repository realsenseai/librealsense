// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#ifdef ENABLE_STATS
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>  // linked with libcurl on every non-Windows platform
#endif
#include "../rs-config.h"        // config_file, configurations::stats
#include "../device-model.h"     // configurations, device_model, light_blue
#include "../model-views.h"      // hyperlink
#include "../ux-window.h"        // ux_window (consent popup font)
#include "../subdevice-model.h"  // subdevice_model::wait_for_stop
#include <librealsense2/rs.hpp>  // rs2::rum::is_cloud_enabled, rs2::rum::get_report_path
#include <rsutils/os/atomic-write-file.h>
#include <rsutils/os/file-lock.h>
#include <rsutils/json.h>
#include <rsutils/json-config.h>
#include <rsutils/string/hexdump.h>
#include <rsutils/string/from.h>
#include <imgui.h>
#include <thread>
#include <chrono>
#endif  // ENABLE_STATS

#include "rum-uploader.h"
#include "../http/http-uploader.h"
#include <rsutils/easylogging/easyloggingpp.h>


namespace rs2 {


#ifndef ENABLE_STATS

// Dummy functions - built without RUM collection/upload; the whole feature compiles to no-ops.
std::string rum_uploader::saved_report() { return std::string(); }
bool rum_uploader::saved_report_has_usage() { return false; }
bool rum_uploader::upload( std::string const & ) { LOG_WARNING( "RUM upload unavailable: built without ENABLE_STATS" ); return false; }
void rum_uploader::start() {}
void rum_uploader::upload_async( std::function< void( bool ) > ) {}
rum_uploader::~rum_uploader() {}
void rum_uploader::upload_data( ux_window & ) {}
void rum_uploader::draw_consent_popup( ux_window & ) {}
void rum_uploader::join_pending_stops( std::shared_ptr< std::vector< std::unique_ptr< device_model > > > ) {}

#else  // ENABLE_STATS


// ---- tunables ----
static char const * RUM_ENDPOINT = "https://telemetry.realsenseai.com/v1/rum";
static char const * PRIVACY_POLICY_URL = "https://realsenseai.github.io/librealsense/privacy-policy.html";
static char const * CONSENT_POPUP_ID = "Help improve RealSense";
static char const * CONSENT_TITLE = "RealSense collects usage data to improve SDK performance and functionality.";
static const int  DEFAULT_UPLOAD_INTERVAL_HOURS = 24;   // 0 disables the throttle
static const int  SECONDS_PER_HOUR = 3600;


// The report in the file, or null if it has nothing to upload (missing, unreadable, or only a source_id).
static rsutils::json load_report( std::string const & path )
{
    try
    {
        auto report = rsutils::json_config::load_from_file( path );
        if( ! report.value( "devices", rsutils::json::object() ).empty()        // devices (streams/options nested)
            || ! report.value( "notifications", rsutils::json::array() ).empty()   // notifications (top-level)
            || ! report.value( "apps", rsutils::json::object() ).empty() )         // apps (a run with no camera)
            return report;
    }
    catch( ... ) {}
    return {};
}


// A file next to rum.json
static std::string rum_file( char const * name )
{
    auto path = rs2::rum::get_report_path();
    return path.substr( 0, path.find_last_of( '/' ) + 1 ) + name;
}


// The report being uploaded: moved out of the way of running apps, and kept until it is delivered.
static std::string upload_path() { return rum_file( "rum.upload.json" ); }


// SDK apps hold the same lock while they save.
static std::string lock_path() { return rum_file( "rum.lock" ); }


std::string rum_uploader::saved_report()
{
    rsutils::os::file_lock lock( lock_path() );
    auto report = load_report( rs2::rum::get_report_path() );
    if( report.is_null() )
        report = load_report( upload_path() );
    return report.is_null() ? std::string() : report.dump( 2 );
}


bool rum_uploader::saved_report_has_usage()
{
    try { return ! saved_report().empty(); }
    catch( ... ) { return false; }  // can't lock: no report folder yet
}


// Move the saved report aside and return it, or null if there is nothing to send. One whose upload failed goes first.
static rsutils::json take_report()
{
    rsutils::os::file_lock lock( lock_path() );
    auto report = load_report( upload_path() );
    if( ! report.is_null() )
        return report;
    report = load_report( rs2::rum::get_report_path() );
    if( report.is_null() || ! rsutils::os::atomic_write_file( upload_path(), report.dump( 2 ) ) )
        return {};
    // Apps go on from an empty report with the same source_id
    rsutils::json const empty = { { "source_id", report.value( "source_id", std::string() ) } };
    if( rsutils::os::atomic_write_file( rs2::rum::get_report_path(), empty.dump( 2 ) ) )
        return report;
    std::remove( upload_path().c_str() );
    return {};
}


static void delete_uploaded( rsutils::json const & report )
{
    rsutils::os::file_lock lock( lock_path() );
    if( load_report( upload_path() ) == report )  // else another Viewer sent it too, and already moved a newer one here
        std::remove( upload_path().c_str() );
}


static std::string sha256_hex( std::string const & data )
{
    unsigned char digest[32];
#ifdef _WIN32
    bool ok = BCRYPT_SUCCESS( BCryptHash( BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
                                          (PUCHAR)data.data(), (ULONG)data.size(),
                                          digest, (ULONG)sizeof( digest ) ) );
#else
    unsigned int digest_size = 0;
    EVP_MD const * md = EVP_sha256();
    bool ok = md && ( EVP_Digest( data.data(), data.size(), digest, &digest_size, md, nullptr ) == 1 );
#endif
    if( ! ok )
    {
        LOG_ERROR( "SHA-256 of the RUM report failed" );
        return std::string();
    }
    return rsutils::string::from() << rsutils::string::hexdump( digest, sizeof( digest ) );
}


bool rum_uploader::upload( std::string const & json_report )
{
    // Refuse to send without consent, so no caller can leak data by forgetting to check.
    if( ! rs2::rum::is_cloud_enabled() )
    {
        LOG_WARNING( "RUM upload refused: cloud upload not consented" );
        return false;
    }

    // The file is stored readable; the indentation is a third of it and carries nothing.
    auto body = rsutils::json::parse( json_report ).dump();

    // The server answers 403 unless this header carries the body's SHA-256.
    http::http_uploader uploader;
    return uploader.upload( RUM_ENDPOINT, body, "x-amz-content-sha256: " + sha256_hex( body ) );
}


static bool upload_saved_reports()
{
    if( ! rum_uploader::saved_report_has_usage() )
        return false;
    // At most two: one left from an upload that failed, and the current one
    for( int i = 0; i < 2; ++i )
    {
        auto report = take_report();
        if( report.is_null() )
            return i > 0;
        if( ! rum_uploader::upload( report.dump() ) )
            return false;
        delete_uploaded( report );
        LOG_INFO( "RUM report uploaded to " << RUM_ENDPOINT );
    }
    return true;
}


static void run_boot_upload()
{
    try
    {
        if( ! rs2::rum::is_cloud_enabled() )
            return;

        // Throttle boot uploads to at most once per interval, read from config (no UI; default
        // 24h, 0 disables). The last-upload time persists in the same config file.
        auto & cfg = config_file::instance();
        int interval_hours = cfg.get_or_default( configurations::stats::rum_upload_interval_hours, DEFAULT_UPLOAD_INTERVAL_HOURS );
        auto now = std::chrono::duration_cast< std::chrono::seconds >(
                       std::chrono::system_clock::now().time_since_epoch() ).count();
        long long last = cfg.get_or_default< long long >( configurations::stats::rum_last_upload, 0 );
        if( last > now )
            last = now;  // future timestamp (clock skew / corrupt config) - invalidate to now
        if( interval_hours > 0 && now - last < (long long)interval_hours * SECONDS_PER_HOUR )
            return;  // uploaded recently

        if( upload_saved_reports() )
            cfg.set( configurations::stats::rum_last_upload, now );
    }
    catch( std::exception const & e ) { LOG_ERROR( "RUM upload error: " << e.what() ); }
}


void rum_uploader::start()
{
    if( _uploading.exchange( true ) )
        return;  // an upload (boot or manual) is already running; don't overwrite it or block the UI thread
    if( _thread.joinable() )
        _thread.join();  // the previous worker has finished (gate was clear); join is instant
    _thread = std::thread( [this]() { run_boot_upload(); _uploading = false; } );
}


void rum_uploader::upload_async( std::function< void( bool ) > on_done )
{
    if( _uploading.exchange( true ) )
        return;  // an upload is already running; don't block the caller
    if( _thread.joinable() )
        _thread.join();  // the previous worker has finished (gate was clear); join is instant
    _thread = std::thread( [this, on_done = std::move( on_done )]()
    {
        bool ok = false;
        try
        {
            ok = upload_saved_reports();
            if( ! ok )
                LOG_ERROR( "RUM upload failed" );
        }
        catch( std::exception const & e ) { LOG_ERROR( "RUM upload error: " << e.what() ); }
        if( on_done )
            on_done( ok );
        _uploading = false;
    } );
}


rum_uploader::~rum_uploader()
{
    if( _thread.joinable() )
        _thread.join();
}


void rum_uploader::draw_consent_popup( ux_window & window )
{
    auto const & style = ImGui::GetStyle();
    // Wide enough that the title line never wraps - measured in the font it is drawn with.
    ImGui::PushFont( window.get_large_font() );
    float const title_width = ImGui::CalcTextSize( CONSENT_TITLE ).x;
    ImGui::PopFont();
    ImGui::SetNextWindowSize( { title_width + style.WindowPadding.x * 2, 0.f } );
    if( ! ImGui::BeginPopupModal( CONSENT_POPUP_ID, nullptr,
        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove ) )
        return;

    ImGui::PushFont( window.get_large_font() );
    ImGui::TextUnformatted( CONSENT_TITLE );
    ImGui::PopFont();
    ImGui::TextWrapped( "This is entirely voluntary and does not include images, video, or personally identifying details." );
    ImGui::Spacing();
    // The default frame color equals the popup background, which would leave the box invisible.
    ImGui::PushStyleColor( ImGuiCol_FrameBg, button_color );
    ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( style.FramePadding.x, 1.f ) );  // box the height of the text
    ImGui::Checkbox( "##rum_consent", &_consented );
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    ImGui::SameLine( 0.f, style.ItemInnerSpacing.x );
    ImGui::TextWrapped( "I consent to the collection and processing of information as described in the Privacy Policy." );
    if( ImGui::IsItemClicked() )
        _consented = ! _consented;  // clicking the text toggles the box too
    ImGui::Spacing();
    ImGui::TextWrapped( "You can change this any time in Settings > Online Services." );
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    RsImGui::RsImButton( [&]()
    {
        if( ImGui::Button( "Accept", ImVec2( 110, 26 ) ) )
        {
            // save now: the upload thread reads consent from disk
            config_file::instance().set_and_save( configurations::stats::rum_cloud_enabled, true );
            start();
            ImGui::CloseCurrentPopup();
        }
    }, ! _consented );
    ImGui::SameLine();
    if( ImGui::Button( "Decline", ImVec2( 110, 26 ) ) )
    {
        config_file::instance().set_and_save( configurations::stats::rum_cloud_enabled, false );
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    ImGui::PushStyleColor( ImGuiCol_Button, ImVec4( 0.f, 0.f, 0.f, 0.f ) );
    ImGui::PushStyleColor( ImGuiCol_ButtonHovered, ImVec4( 0.f, 0.f, 0.f, 0.f ) );
    ImGui::PushStyleColor( ImGuiCol_ButtonActive, ImVec4( 0.f, 0.f, 0.f, 0.f ) );
    ImGui::PushStyleColor( ImGuiCol_Text, light_blue );
    ImGui::SetCursorPosX( ImGui::GetWindowContentRegionMax().x
                          - ImGui::CalcTextSize( "Privacy Policy" ).x - style.FramePadding.x * 2 );
    hyperlink( window, "Privacy Policy", PRIVACY_POLICY_URL );
    ImGui::PopStyleColor( 4 );
    ImGui::EndPopup();
}


void rum_uploader::upload_data( ux_window & window )
{
    // First-run consent: decided once (missing -> ask; true/false -> silent). Persists immediately.
    static bool startup_done = false;
    if( ! startup_done )
    {
        if( ! config_file::instance().contains( configurations::stats::rum_cloud_enabled ) )
            ImGui::OpenPopup( CONSENT_POPUP_ID );  // first run: ask; nothing saved yet, so no upload this session
        else
            start();  // background-upload the previous session's saved report
        startup_done = true;
    }
    draw_consent_popup( window );
}


void rum_uploader::join_pending_stops( std::shared_ptr< std::vector< std::unique_ptr< device_model > > > device_models )
{
    // stop() runs asynchronously and is where streamed-duration is recorded, so join any pending
    // stop here; the session is persisted automatically when the SDK context is destroyed.
    for( auto && dm : *device_models )
        for( auto && sub : dm->subdevices )
            try { sub->wait_for_stop(); } catch( ... ) {}
}


#endif  // ENABLE_STATS


}  // namespace rs2
