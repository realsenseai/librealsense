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
    static const float LABEL_COLUMN = 75;  // where the package details' values start, after their labels

    // The look both Load Weights dialogs share: a centered, rounded modal with rounded controls
    static void push_dialog_style( ux_window & window )
    {
        ImGui::SetNextWindowPos( { window.width() / 2, window.height() / 2 }, ImGuiCond_Always, { 0.5f, 0.5f } );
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
    }

    static void pop_dialog_style()
    {
        ImGui::PopStyleVar( 4 );
        ImGui::PopStyleColor( 7 );
    }

    static const ImGuiWindowFlags DIALOG_FLAGS = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoTitleBar
                                               | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings
                                               | ImGuiWindowFlags_AlwaysAutoResize;

    // Large title with the capability the weights are for as a chip next to it, and a separator below
    static void draw_dialog_title( ux_window & window, const char * title )
    {
        ImGui::PushFont( window.get_large_font() );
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

    // Asks for an .hkrp file and reads it; keeps the previous one when the user cancels
    static void browse_package( std::string & path, std::vector< uint8_t > & package, std::string & error_message )
    {
        auto picked = file_dialog_open( open_file, "Weights Package\0*.hkrp\0", NULL, NULL );
        if( ! picked )
            return;
        std::ifstream file( picked, std::ios::binary );
        if( ! file )
        {
            error_message = rsutils::string::from() << "Could not open file '" << picked << "'";
            return;
        }
        package.assign( std::istreambuf_iterator< char >( file ), std::istreambuf_iterator< char >() );
        path = picked;
    }

    // The package field with Browse, both dialogs' way to pick a package
    static void draw_package_field( ux_window & window, std::string & path, std::vector< uint8_t > & package,
                                    std::string & error_message )
    {
        ImGui::TextDisabled( "Package (.hkrp)" );
        std::string name = path.empty() ? "No file selected" : get_file_name( path );
        ImGui::PushItemWidth( DIALOG_WIDTH - DIALOG_PAD - ImGui::GetCursorPosX() - BROWSE_WIDTH - ImGui::GetStyle().ItemSpacing.x );
        ImGui::InputText( "##nn_package", &name[0], name.size() + 1, ImGuiInputTextFlags_ReadOnly );
        ImGui::PopItemWidth();
        if( ! path.empty() && ImGui::IsItemHovered() )
            RsImGui::CustomTooltip( "%s", path.c_str() );
        ImGui::SameLine();
        if( ImGui::Button( "Browse...", { BROWSE_WIDTH, 0 } ) )
            browse_package( path, package, error_message );
        if( ImGui::IsItemHovered() )
            window.link_hovered();
    }

    // The blue Load button, after a Cancel / Close one on the same line; true when clicked
    static bool draw_load_button( ux_window & window, bool disabled, bool has_package )
    {
        bool clicked = false;
        ImGui::PushStyleColor( ImGuiCol_Button, regular_blue );
        ImGui::PushStyleColor( ImGuiCol_ButtonHovered, light_blue );
        ImGui::PushStyleColor( ImGuiCol_ButtonActive, light_blue );
        ImGui::PushStyleColor( ImGuiCol_Text, white );
        RsImGui::RsImButton( [&]() { clicked = ImGui::ButtonEx( "Load", BUTTON_SIZE ); }, disabled );
        ImGui::PopStyleColor( 4 );
        if( ImGui::IsItemHovered() )  // false while disabled
            window.link_hovered();
        if( ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( "%s", has_package ? "Load the weights and run them in the object detector"
                                                      : "Browse for a package first" );
        return clicked;
    }

    nn_upload_notification_model::nn_upload_notification_model( std::shared_ptr< nn_upload_manager > manager )
        : process_notification_model( manager )
    {
        // Shown only as the progress dialog, which stays up across the camera restart
        expanded = true;
        visible = false;
        enable_expand = false;
        enable_dismiss = false;
        message = "Load Weights";
        severity = RS2_LOG_SEVERITY_INFO;
        pinned = true;
        forced = true;
        _progress_bar.last_progress_time = std::chrono::system_clock::now();
    }

    void nn_upload_notification_model::draw_expanded( ux_window & win, std::string & error_message )
    {
        bool const done = update_manager->done();
        bool const failed = update_manager->failed();
        int const progress = update_manager->get_progress();

        push_dialog_style( win );
        const char * popup_name = "##nn_load_progress";
        ImGui::OpenPopup( popup_name );
        if( ImGui::BeginPopupModal( popup_name, nullptr, DIALOG_FLAGS ) )
        {
            draw_dialog_title( win, failed ? "Loading Failed" : done ? "Weights Loaded" : "Loading Weights" );
            ImGui::PushTextWrapPos( DIALOG_WIDTH - DIALOG_PAD );

            if( failed )
            {
                std::string error;
                update_manager->check_error( error );
                ImGui::PushStyleColor( ImGuiCol_Text, light_red );
                ImGui::TextUnformatted( ( rsutils::string::from() << textual_icons::exclamation_triangle << "  " << error ).str().c_str() );
                ImGui::PopStyleColor();
                ImGui::Spacing();
                ImGui::Spacing();
                draw_package_field( win, _retry_path, _retry_package, error_message );
            }
            else
            {
                if( done )
                {
                    ImGui::PushStyleColor( ImGuiCol_Text, greenish );
                    ImGui::Text( "%s", ( rsutils::string::from() << textual_icons::check << "  " ).str().c_str() );
                    ImGui::PopStyleColor();
                    ImGui::SameLine( 0, 0 );
                }
                ImGui::TextUnformatted( done                 ? "The camera restarted with your weights"
                                        : progress < WRITING  ? "Sending the package to the camera..."
                                        : progress < UPLOADED ? "Writing the weights to the camera..."
                                                              : "Waiting for the camera to restart..." );
                ImGui::Spacing();
                // The bar draws itself without an item: the percentage goes to its right, then the cursor below both
                std::string percent = rsutils::string::from() << progress << "%";
                float const bar_w = DIALOG_WIDTH - 2 * DIALOG_PAD - ImGui::CalcTextSize( "100%" ).x - 10;
                ImVec2 const bar_pos = ImGui::GetCursorScreenPos();
                if( done )  // a full green bar, in the frame the progress bar draws
                {
                    ImGui::GetWindowDrawList()->AddRectFilled( bar_pos, { bar_pos.x + bar_w, bar_pos.y + 20 }, ImColor( black ) );
                    ImGui::GetWindowDrawList()->AddRectFilled( { bar_pos.x + 3, bar_pos.y + 3 },
                                                               { bar_pos.x + bar_w - 4, bar_pos.y + 17 }, ImColor( greenish ) );
                }
                else
                    draw_progress_bar( win, int( bar_w ) );
                ImGui::SetCursorScreenPos( { bar_pos.x + bar_w + 10, bar_pos.y + 2 } );
                ImGui::TextUnformatted( percent.c_str() );
                ImGui::SetCursorScreenPos( { bar_pos.x, bar_pos.y + 25 } );
                ImGui::Dummy( { 0, 0 } );
                if( ! done )
                    ImGui::TextDisabled( "Keep the camera connected while it loads." );
            }
            ImGui::PopTextWrapPos();

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            int const buttons = failed ? 2 : 1;
            ImGui::SetCursorPosX( DIALOG_WIDTH - DIALOG_PAD - buttons * BUTTON_SIZE.x - ( buttons - 1 ) * ImGui::GetStyle().ItemSpacing.x );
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
                ! done && ! failed );
            if( ImGui::IsItemHovered() )  // false while disabled
                win.link_hovered();
            if( ! done && ! failed && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
                RsImGui::CustomTooltip( "%s", "Wait for the weights to load" );
            if( failed )
            {
                ImGui::SameLine();
                if( draw_load_button( win, _retry_package.empty(), ! _retry_package.empty() ) )
                {
                    auto manager = std::static_pointer_cast< nn_upload_manager >( update_manager )->retry( std::move( _retry_package ) );
                    _retry_package.clear();
                    _retry_path.clear();
                    update_manager = manager;
                    _progress_bar = progress_bar();
                    _progress_bar.last_progress_time = std::chrono::system_clock::now();
                    auto self = shared_from_this();
                    manager->start( [self]( std::function< void() > action ) { self->invoke( action ); } );
                }
            }
            ImGui::EndPopup();
        }
        pop_dialog_style();
    }

    void nn_upload_model::open()
    {
        _open_requested = true;
        _unsupported_reason.clear();
        try
        {
            _loader.is_upload_supported( &_unsupported_reason );
        }
        catch( const std::exception & e )
        {
            _unsupported_reason = e.what();
        }
    }



    void nn_upload_model::render( ux_window & window, viewer_model & viewer, device_model & model, std::string & error_message )
    {
        std::string serial = _loader.supports( RS2_CAMERA_INFO_SERIAL_NUMBER ) ? _loader.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) : "";
        std::string window_name = "Load Weights##" + serial;
        if( _open_requested )
        {
            ImGui::OpenPopup( window_name.c_str() );
            _open_requested = false;
        }

        push_dialog_style( window );
        if( ImGui::BeginPopupModal( window_name.c_str(), nullptr, DIALOG_FLAGS ) )
        {
            draw_dialog_title( window, "Load Your Weights" );

            ImGui::PushTextWrapPos( DIALOG_WIDTH - DIALOG_PAD );
            ImGui::TextUnformatted( "Put the package you converted with RealSense Perception (.hkrp) on the camera. "
                                    "The camera's object detector then runs with your weights and reports each object "
                                    "it finds, with its distance." );
            ImGui::Spacing();
            ImGui::TextDisabled( "The camera restarts once the weights are loaded. Keep it connected while it loads." );
            ImGui::Spacing();
            ImGui::Spacing();

            draw_package( window, serial, error_message );

            bool const streaming = model.is_streaming();
            if( ! _unsupported_reason.empty() || streaming )
            {
                ImGui::Spacing();
                ImGui::PushStyleColor( ImGuiCol_Text, yellow );
                ImGui::TextUnformatted( ! _unsupported_reason.empty() ? _unsupported_reason.c_str()
                                                                      : "Stop streaming to load weights" );
                ImGui::PopStyleColor();
            }
            ImGui::PopTextWrapPos();

            draw_footer( window, viewer, _package.empty() || streaming || ! _unsupported_reason.empty() );
            ImGui::EndPopup();
        }
        pop_dialog_style();
    }

    // The package field with Browse, then what we know about the package and the camera it goes to
    void nn_upload_model::draw_package( ux_window & window, const std::string & serial, std::string & error_message )
    {
        draw_package_field( window, _path, _package, error_message );

        auto meta = [&]( const char * key, const std::string & value )
        {
            ImGui::TextDisabled( "%s", key );
            ImGui::SameLine( DIALOG_PAD + LABEL_COLUMN );
            ImGui::TextUnformatted( value.c_str() );
        };
        ImGui::Spacing();
        if( ! _path.empty() )
        {
            char size[32];
            snprintf( size, sizeof( size ), "%.1f MB", _package.size() / ( 1024. * 1024. ) );
            meta( "size", size );
        }
        meta( "camera", rsutils::string::from() << _loader.get_info( RS2_CAMERA_INFO_NAME ) << "  S/N " << serial );
        if( _loader.supports( RS2_CAMERA_INFO_FIRMWARE_VERSION ) )
            meta( "firmware", _loader.get_info( RS2_CAMERA_INFO_FIRMWARE_VERSION ) );
    }

    // Cancel and Load; Load hands the package to an upload that outlives this dialog and the camera's reset
    void nn_upload_model::draw_footer( ux_window & window, viewer_model & viewer, bool load_disabled )
    {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::SetCursorPosX( DIALOG_WIDTH - DIALOG_PAD - 2 * BUTTON_SIZE.x - ImGui::GetStyle().ItemSpacing.x );
        if( ImGui::Button( "Cancel", BUTTON_SIZE ) )
            ImGui::CloseCurrentPopup();
        if( ImGui::IsItemHovered() )
            window.link_hovered();
        ImGui::SameLine();
        if( draw_load_button( window, load_disabled, ! _package.empty() ) )
        {
            auto manager = std::make_shared< nn_upload_manager >( _loader, viewer.ctx, std::move( _package ) );
            auto n = std::make_shared< nn_upload_notification_model >( manager );
            viewer.not_model->add_notification( n );
            manager->start( [n]( std::function< void() > action ) { n->invoke( action ); } );
            _package.clear();
            _path.clear();
            ImGui::CloseCurrentPopup();
        }
    }
}
