// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "nn-upload-model.h"
#include "device-model.h"
#include "viewer.h"
#include "ux-window.h"
#include "os.h"
#include <realsense_imgui.h>

#include <rsutils/string/from.h>

#include <cfloat>
#include <fstream>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <objbase.h>
#endif

namespace rs2
{
    static bool is_connected( context & ctx, const std::string & serial )
    {
        auto devices = ctx.query_devices();
        for( uint32_t i = 0; i < devices.size(); ++i )
        {
            try
            {
                // Creating the device throws too when it goes away while enumerating, as the camera does on its reset
                device d = devices[i];
                if( d.supports( RS2_CAMERA_INFO_SERIAL_NUMBER ) && d.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) == serial )
                    return true;
            }
            catch( ... ) {}
        }
        return false;
    }

    // Overall progress: the SDK's upload fills [0, UPLOADED], the camera's restart the rest. The SDK reports above
    // SDK_WRITING only while the camera writes flash; the last chunk's 0.9 may come as 0.8999999, hence the tolerance.
    static const int UPLOADED = 95;
    static const float SDK_WRITING = 0.9f;
    static const float SDK_PROGRESS_TOLERANCE = 0.0001f;
    static const int WRITING = int( SDK_WRITING * UPLOADED );
    static const std::chrono::seconds RESTART_TIMEOUT( 15 );

    void nn_upload_manager::process_flow( std::function< void() > cleanup, invoker invoke )
    {
        std::string serial = _dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER );
        log( rsutils::string::from() << "Uploading " << _package.size() << " bytes to slot 0, flash" );
        bool writing = false;
        try
        {
            nn_loader( _dev ).nn_upload( _package, RS2_NN_TARGET_FLASH, 0, true, [&]( float progress )
            {
                _progress = progress * UPLOADED;
                if( progress >= SDK_WRITING - SDK_PROGRESS_TOLERANCE && ! writing )
                {
                    writing = true;
                    log( "Writing the weights to the camera..." );
                }
            } );
        }
        catch( const error & e )
        {
            fail( e.what() );  // the SDK's message only, without the C API call it came from
            return;
        }
        log( "Weights loaded, waiting for the camera to restart..." );

        // The camera resets after the install: wait for it to leave, then to come back. Not seeing it leave is no error:
        // nn_upload already threw if the reset failed, so it only means the restart was quicker than the polling.
        check_for( [&] { return ! is_connected( _ctx, serial ); }, cleanup, RESTART_TIMEOUT );
        if( ! check_for( [&] { return is_connected( _ctx, serial ); }, cleanup, RESTART_TIMEOUT ) )
        {
            fail( rsutils::string::from() << "The weights were loaded, but the camera did not reconnect within "
                                          << RESTART_TIMEOUT.count() << " seconds. Reconnect it to run them" );
            return;
        }
        log( "The camera restarted with your weights" );
        _progress = 100;
        _done = true;
    }

    static const float DIALOG_WIDTH = 480;
    static const float DIALOG_PAD = 15;
    static const ImVec2 BUTTON_SIZE( 130, 30 );
    static const float BROWSE_WIDTH = 82;
    static const float LABEL_COLUMN = 75;  // where the details' values start, after their labels
    static const int STATUS_LINES = 3;     // room the status keeps for the longest SDK error, so the dialog keeps its size
    static const float BAR_HEIGHT = 20;

    // The file the OS dialog returned, once it closed: empty when cancelled
    struct nn_upload_notification_model::package_pick
    {
        std::mutex m;
        bool done = false;
        std::string path;
    };

    // The OS file dialog runs on its own thread, a COM single-threaded apartment as the Windows dialog needs. On the
    // main thread it would block the viewer while the notifications are locked, and could hang there after streaming
    // had set up COM for Media Foundation
    void nn_upload_notification_model::start_pick()
    {
        auto pick = std::make_shared< package_pick >();
        _pick = pick;
        // Where the last package came from, ending in its separator, so the dialog opens in it and not on a file named so
        std::string const folder = config_file::instance().get( configurations::viewer::nn_weights_folder );
        std::thread( [pick, folder]
        {
#ifdef _WIN32
            HRESULT const com = CoInitializeEx( nullptr, COINIT_APARTMENTTHREADED );
#endif
            auto picked = file_dialog_open( open_file, "Weights Package\0*.hkrp\0", folder.empty() ? NULL : folder.c_str(), NULL );
            {
                std::lock_guard< std::mutex > lock( pick->m );
                pick->path = picked ? picked : "";
                pick->done = true;
            }
#ifdef _WIN32
            if( SUCCEEDED( com ) )
                CoUninitialize();
#endif
        } ).detach();
    }

    // Reads the package the dialog returned, if it closed; true when one was read
    bool nn_upload_notification_model::finish_pick( std::string & error_message )
    {
        auto pick = _pick;
        std::string picked;
        {
            std::lock_guard< std::mutex > lock( pick->m );
            if( ! pick->done )
                return false;
            picked = pick->path;
        }
        _pick.reset();
        if( picked.empty() )
            return false;  // cancelled: the previous package stays
        std::ifstream file( picked, std::ios::binary );
        if( ! file )
        {
            error_message = rsutils::string::from() << "Could not open file '" << picked << "'";
            return false;
        }
        _package.assign( std::istreambuf_iterator< char >( file ), std::istreambuf_iterator< char >() );
        _path = picked;
        config_file::instance().set_and_save( configurations::viewer::nn_weights_folder,
                                              picked.substr( 0, picked.find_last_of( "/\\" ) + 1 ) );
        return true;
    }

    static std::string info( const device & dev, rs2_camera_info key )
    {
        return dev.supports( key ) ? dev.get_info( key ) : "?";
    }

    nn_upload_notification_model::nn_upload_notification_model( device dev, context ctx )
        : process_notification_model( nullptr )
        , _dev( dev )
        , _ctx( ctx )
        , _camera( rsutils::string::from() << info( dev, RS2_CAMERA_INFO_NAME ) << "  S/N "
                                           << info( dev, RS2_CAMERA_INFO_SERIAL_NUMBER ) )
        , _firmware( info( dev, RS2_CAMERA_INFO_FIRMWARE_VERSION ) )
    {
        // Shown only as the dialog, which stays up across the camera restart
        expanded = true;
        visible = false;
        enable_expand = false;
        enable_dismiss = false;
        message = "Load Weights";
        severity = RS2_LOG_SEVERITY_INFO;
        pinned = true;
        forced = true;
        try
        {
            nn_loader( dev ).is_upload_supported( &_unsupported_reason );
        }
        catch( const std::exception & e )
        {
            _unsupported_reason = e.what();
        }
    }

    // One modal for the whole load, from picking the package to the result: only its title, status, bar and buttons'
    // states change, so it keeps its place and size
    void nn_upload_notification_model::draw_expanded( ux_window & win, std::string & error_message )
    {
        bool const started = update_manager != nullptr;
        bool const done = started && update_manager->done();
        bool const failed = started && update_manager->failed();
        bool const busy = started && ! done && ! failed;

        ImGui::SetNextWindowPos( { win.width() / 2, win.height() / 2 }, ImGuiCond_Always, { 0.5f, 0.5f } );
        ImGui::SetNextWindowSizeConstraints( { DIALOG_WIDTH, 0 }, { DIALOG_WIDTH, FLT_MAX } );
        ImGui::PushStyleColor( ImGuiCol_PopupBg, sensor_bg );
        ImGui::PushStyleColor( ImGuiCol_TextSelectedBg, light_grey );
        ImGui::PushStyleColor( ImGuiCol_Text, light_grey );
        ImGui::PushStyleColor( ImGuiCol_FrameBg, dark_sensor_bg );
        ImGui::PushStyleColor( ImGuiCol_Button, button_color );
        ImGui::PushStyleColor( ImGuiCol_ButtonHovered, button_color + 0.1f );
        ImGui::PushStyleColor( ImGuiCol_ButtonActive, button_color + 0.1f );
        ImGui::PushStyleVar( ImGuiStyleVar_WindowPadding, ImVec2( DIALOG_PAD, 12 ) );
        ImGui::PushStyleVar( ImGuiStyleVar_WindowRounding, 6 );
        ImGui::PushStyleVar( ImGuiStyleVar_FrameRounding, 6 );
        ImGui::PushStyleVar( ImGuiStyleVar_FramePadding, ImVec2( 8, 5 ) );

        const char * popup_name = "##nn_load_weights";
        ImGui::OpenPopup( popup_name );
        auto flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                   | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
        if( ImGui::BeginPopupModal( popup_name, nullptr, flags ) )
        {
            draw_title( win, failed ? "Loading Failed" : done ? "Weights Loaded" : busy ? "Loading Weights" : "Load Your Weights" );

            ImGui::PushTextWrapPos( DIALOG_WIDTH - DIALOG_PAD );
            ImGui::TextUnformatted( "Put the package you converted with RealSense Perception (.hkrp) on the camera. "
                                    "The camera's object detector then runs with your weights and reports each object "
                                    "it finds, with its distance." );
            ImGui::Spacing();
            ImGui::TextDisabled( "The camera restarts once the weights are loaded. Keep it connected while it loads." );
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            ImGui::Spacing();

            // Another package can be picked before a load and after a failed one
            ImGui::BeginDisabled( busy || done );
            draw_package( win, error_message );
            ImGui::EndDisabled();
            draw_status( win, started, done, failed );
            draw_footer( win, busy, done );
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar( 4 );
        ImGui::PopStyleColor( 7 );
    }

    // Large title with the capability the weights are for as a chip next to it, and a separator below
    void nn_upload_notification_model::draw_title( ux_window & win, const char * title )
    {
        ImGui::PushFont( win.get_large_font() );
        ImGui::PushStyleColor( ImGuiCol_Text, white );
        ImGui::Text( "%s", title );
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::SameLine( 0, 12 );
        const char * chip = "Object Detection";
        ImVec2 size = ImGui::CalcTextSize( chip );
        ImVec2 p = ImGui::GetCursorScreenPos();
        p.y += 3;
        ImGui::GetWindowDrawList()->AddRectFilled( p, { p.x + size.x + 12, p.y + size.y + 4 },
                                                   ImColor( sensor_header_light_blue ), ( size.y + 4 ) / 2 );
        ImGui::GetWindowDrawList()->AddText( { p.x + 6, p.y + 2 }, ImColor( white ), chip );
        ImGui::Dummy( { size.x + 12, size.y + 7 } );
        ImGui::Separator();
        ImGui::Spacing();
    }

    // The package field with Browse, then the package's size and the camera it goes to
    void nn_upload_notification_model::draw_package( ux_window & win, std::string & error_message )
    {
        ImGui::TextDisabled( "Package (.hkrp)" );
        std::string name = _path.empty() ? "No file selected" : get_file_name( _path );
        ImGui::PushItemWidth( DIALOG_WIDTH - DIALOG_PAD - ImGui::GetCursorPosX() - BROWSE_WIDTH - ImGui::GetStyle().ItemSpacing.x );
        ImGui::InputText( "##nn_package", &name[0], name.size() + 1, ImGuiInputTextFlags_ReadOnly );
        ImGui::PopItemWidth();
        if( ! _path.empty() && ImGui::IsItemHovered() )
            RsImGui::CustomTooltip( "%s", _path.c_str() );
        ImGui::SameLine();
        // Disabled while the file dialog is open. A package picked after a failed load starts over: the failure was
        // about the previous one
        ImGui::BeginDisabled( _pick != nullptr );
        if( ImGui::Button( "Browse...", { BROWSE_WIDTH, 0 } ) )
            start_pick();
        ImGui::EndDisabled();
        if( ImGui::IsItemHovered() )  // false while disabled
            win.link_hovered();
        if( _pick && finish_pick( error_message ) )
            update_manager = nullptr;

        auto meta = [&]( const char * key, const std::string & value )
        {
            ImGui::TextDisabled( "%s", key );
            ImGui::SameLine( DIALOG_PAD + LABEL_COLUMN );
            ImGui::TextUnformatted( value.c_str() );
        };
        ImGui::Spacing();
        char size[32] = "-";  // a line either way, so picking a package keeps the dialog's size
        if( ! _path.empty() && _package.size() < 100 * 1024 )
            snprintf( size, sizeof( size ), "%.1f KB", _package.size() / 1024. );
        else if( ! _path.empty() )
            snprintf( size, sizeof( size ), "%.1f MB", _package.size() / ( 1024. * 1024. ) );
        meta( "size", size );
        meta( "camera", _camera );
        meta( "firmware", _firmware );
    }

    // What is happening, in a fixed-height area, then the bar: animated while loading, full and green once loaded
    void nn_upload_notification_model::draw_status( ux_window & win, bool started, bool done, bool failed )
    {
        int const progress = started ? update_manager->get_progress() : 0;
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::BeginChild( "##nn_status", { 0, STATUS_LINES * ImGui::GetTextLineHeightWithSpacing() }, false,
                           ImGuiWindowFlags_NoScrollbar );
        ImGui::PushTextWrapPos( ImGui::GetContentRegionAvail().x );
        auto text = [&]( const ImVec4 & color, const std::string & s )
        {
            ImGui::PushStyleColor( ImGuiCol_Text, color );
            ImGui::TextUnformatted( s.c_str() );
            ImGui::PopStyleColor();
        };
        if( failed )
        {
            std::string error;
            update_manager->check_error( error );
            text( light_red, rsutils::string::from() << textual_icons::exclamation_triangle << "  " << error );
        }
        else if( done )
            text( greenish, rsutils::string::from() << textual_icons::check << "  The camera restarted with your weights" );
        else if( started )
            text( light_grey, progress < WRITING    ? "Sending the package to the camera..."
                              : progress < UPLOADED ? "Writing the weights to the camera..."
                                                    : "Waiting for the camera to restart..." );
        else if( ! _unsupported_reason.empty() )
            text( yellow, _unsupported_reason );
        else
            text( grey, _path.empty() ? "Browse for a package, then Load." : "Ready to load." );
        ImGui::PopTextWrapPos();
        ImGui::EndChild();

        // The bar draws itself without an item: the percentage goes to its right, then the cursor below both
        float const bar_w = DIALOG_WIDTH - 2 * DIALOG_PAD - ImGui::CalcTextSize( "100%" ).x - 10;
        ImVec2 const bar_pos = ImGui::GetCursorScreenPos();
        if( started && ! done && ! failed )
            draw_progress_bar( win, int( bar_w ) );
        else  // in the frame the progress bar draws: empty, or full and green
        {
            ImGui::GetWindowDrawList()->AddRectFilled( bar_pos, { bar_pos.x + bar_w, bar_pos.y + BAR_HEIGHT }, ImColor( black ) );
            if( done )
                ImGui::GetWindowDrawList()->AddRectFilled( { bar_pos.x + 3, bar_pos.y + 3 },
                                                           { bar_pos.x + bar_w - 4, bar_pos.y + BAR_HEIGHT - 3 },
                                                           ImColor( greenish ) );
        }
        ImGui::SetCursorScreenPos( { bar_pos.x + bar_w + 10, bar_pos.y + 2 } );
        ImGui::Text( "%d%%", done ? 100 : failed ? 0 : progress );
        ImGui::SetCursorScreenPos( { bar_pos.x, bar_pos.y + BAR_HEIGHT + 5 } );
        ImGui::Dummy( { 0, 0 } );
    }

    // Close, and the blue Load, which starts a load or, after a failed one, another
    void nn_upload_notification_model::draw_footer( ux_window & win, bool busy, bool done )
    {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::SetCursorPosX( DIALOG_WIDTH - DIALOG_PAD - 2 * BUTTON_SIZE.x - ImGui::GetStyle().ItemSpacing.x );
        RsImGui::RsImButton(
            [&]()
            {
                if( ImGui::ButtonEx( "Close", BUTTON_SIZE ) )
                {
                    expanded = false;
                    pinned = false;
                    to_close = true;
                    ImGui::CloseCurrentPopup();
                }
            },
            busy );
        if( ImGui::IsItemHovered() )  // false while disabled
            win.link_hovered();
        if( busy && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( "%s", "Wait for the weights to load" );

        ImGui::SameLine();
        // Once loaded, the camera restarted as a new device: loading again goes through its panel
        bool const load_disabled = busy || done || _package.empty() || ! _unsupported_reason.empty();
        bool clicked = false;
        // Blue only when it can be clicked: dimmed blue reads as enabled
        ImGui::PushStyleColor( ImGuiCol_Button, load_disabled ? button_color : regular_blue );
        ImGui::PushStyleColor( ImGuiCol_ButtonHovered, light_blue );
        ImGui::PushStyleColor( ImGuiCol_ButtonActive, light_blue );
        ImGui::PushStyleColor( ImGuiCol_Text, white );
        RsImGui::RsImButton( [&]() { clicked = ImGui::ButtonEx( "Load", BUTTON_SIZE ); }, load_disabled );
        ImGui::PopStyleColor( 4 );
        if( ImGui::IsItemHovered() )  // false while disabled
            win.link_hovered();
        if( ! busy && ! done && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( "%s", _package.empty() ? "Browse for a package first"
                                                           : "Load the weights and run them in the object detector" );
        if( clicked )
        {
            auto manager = std::make_shared< nn_upload_manager >( _dev, _ctx, _package );
            update_manager = manager;
            _progress_bar = progress_bar();
            _progress_bar.last_progress_time = std::chrono::system_clock::now();
            auto self = shared_from_this();
            manager->start( [self]( std::function< void() > action ) { self->invoke( action ); } );
        }
    }

    void nn_upload_model::open( viewer_model & viewer ) const
    {
        viewer.not_model->add_notification( std::make_shared< nn_upload_notification_model >( _loader, viewer.ctx ) );
    }
}
