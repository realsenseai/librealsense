// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2017 RealSense, Inc. All Rights Reserved.

#ifdef _MSC_VER
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "viewer.h"
#include "os.h"

#include "udev-rules.h"

#include <opengl3.h>

#include <imgui_internal.h>
#include <realsense_imgui.h>

#define ARCBALL_CAMERA_IMPLEMENTATION
#include <third-party/arcball_camera.h>

#include <rsutils/accelerators/gpu.h>
#include <rsutils/os/special-folder.h>
#include <rsutils/string/trim-newlines.h>
#include <rsutils/string/split.h>
#include <common/utilities/imgui/wrap.h>
#include <common/labeled-point-cloud-utilities.h>
#include <common/utilities/com/center-of-mass.h>
#include <librealsense2/rsutil.h>

#include <rsutils/easylogging/easyloggingpp.h>
#include <regex>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace rs2
{
    template <typename T>
    T non_negative(const T& input)
    {
        return std::max(static_cast<T>(0), input);
    }

    // Allocates a frameset from points and texture frames
    frameset_allocator::frameset_allocator(viewer_model* viewer) : owner(viewer),
        filter([this](frame f, frame_source& s)
    {
        std::vector<rs2::frame> frame_vec;
        auto tex = owner->get_last_texture()->get_last_frame(true);
        if (tex)
        {
            frame_vec.push_back(tex);
            frame_vec.push_back(f);
            auto frame = s.allocate_composite_frame(frame_vec);
            if (frame)
                s.frame_ready(std::move(frame));
        }
        else
            s.frame_ready(std::move(f));
    }) {}

    // Need out of class declaration to take reference
    const rs2_option save_to_ply::OPTION_IGNORE_COLOR;
    const rs2_option save_to_ply::OPTION_PLY_MESH;
    const rs2_option save_to_ply::OPTION_PLY_BINARY;
    const rs2_option save_to_ply::OPTION_PLY_NORMALS;

    void viewer_model::set_export_popup(ImFont* large_font, ImFont* font, rect stream_rect, std::string& error_message, config_file& temp_cfg)
    {
        float font_size = (float)temp_cfg.get( configurations::window::font_size ); 
        float w = 32.f * font_size;
        float h = 20.f * font_size;
        float x0 = stream_rect.x + stream_rect.w / 3;
        float y0 = stream_rect.y + stream_rect.h / 3;
        ImGui::SetNextWindowPos({ x0, y0 });
        ImGui::SetNextWindowSize({ w, h });

        auto flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;

        RsImGui_ScopePushFont(font);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, sensor_bg);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(15, 15));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 1);

        static export_type tab = export_type::ply;
        if (ImGui::BeginPopupModal("Export", nullptr, flags))
        {
            ImGui::PushStyleColor(ImGuiCol_Button, sensor_bg);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sensor_bg);
            ImGui::PushFont(large_font);
            for (auto& exporter : exporters)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, tab != exporter.first ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, tab != exporter.first ? light_grey : light_blue);
                ImGui::SameLine();
                if (ImGui::Button(exporter.second.name.c_str(), { w / exporters.size() - 50, 30 }))
                {
                    config_file::instance().set(configurations::viewer::settings_tab, tab);
                    temp_cfg.set(configurations::viewer::settings_tab, tab);
                    tab = exporter.first;
                }
                ImGui::PopStyleColor(2);
            }

            ImGui::PopFont();
            if (tab == export_type::ply)
            {
                bool mesh = temp_cfg.get(configurations::ply::mesh);
                bool use_normals = temp_cfg.get(configurations::ply::use_normals);
                if (!mesh) use_normals = false;
                int encoding = temp_cfg.get(configurations::ply::encoding);

                ImGui::PushStyleColor(ImGuiCol_Text, grey);
                ImGui::Text("Polygon File Format defines a flexible systematic scheme for storing 3D data");
                ImGui::PopStyleColor();
                ImGui::NewLine();
                ImGui::Separator();
                if (ImGui::Checkbox("Meshing", &mesh))
                {
                    temp_cfg.set(configurations::ply::mesh, mesh);
                }
                ImGui::PushStyleColor(ImGuiCol_Text, grey);
                ImGui::Text("         Use faces for meshing by connecting each group of 3 adjacent points");
                ImGui::PopStyleColor();
                ImGui::Separator();

                if (!mesh)
                {
                    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);
                    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, black);
                    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, black);
                }
                if (ImGui::Checkbox("Normals", &use_normals))
                {
                    if (!mesh)
                        use_normals = false;
                    else
                        temp_cfg.set(configurations::ply::use_normals, use_normals);
                }
                if (!mesh)
                {
                    if (ImGui::IsItemHovered())
                    {
                        RsImGui::CustomTooltip("Enable meshing to allow vertex normals calculation");
                    }
                    ImGui::PopStyleColor(2);
                    ImGui::PopStyleVar();
                }

                ImGui::PushStyleColor(ImGuiCol_Text, grey);
                ImGui::Text("         Calculate vertex normals and add them to the PLY");
                ImGui::PopStyleColor();
                ImGui::Separator();

                ImGui::Text("Encoding:");
                ImGui::PushStyleColor(ImGuiCol_Text, grey);
                ImGui::Text("Save PLY as binary, or as a larger textual human-readable file");
                ImGui::PopStyleColor();
                if (ImGui::RadioButton("Textual", encoding == configurations::ply::textual))
                {
                    encoding = configurations::ply::textual;
                    temp_cfg.set(configurations::ply::encoding, encoding);
                }
                if (ImGui::RadioButton("Binary", encoding == configurations::ply::binary))
                {
                    encoding = configurations::ply::binary;
                    temp_cfg.set(configurations::ply::encoding, encoding);
                }

                auto curr_exporter = exporters.find(tab);
                if (curr_exporter == exporters.end()) // every tab should have a corresponding exporter
                    error_message = "Exporter not implemented";
                else
                {
                    curr_exporter->second.options[rs2::save_to_ply::OPTION_PLY_MESH] = mesh;
                    curr_exporter->second.options[rs2::save_to_ply::OPTION_PLY_NORMALS] = use_normals;
                    curr_exporter->second.options[rs2::save_to_ply::OPTION_PLY_BINARY] = encoding;
                }
            }

            ImGui::PopStyleColor(2); // button color

            auto apply = [&]() {
                update_configuration(&temp_cfg);
            };

            ImGui::PushStyleColor(ImGuiCol_Button, button_color);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_color + 0.1f);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_color + 0.1f);

            ImGui::SetCursorScreenPos({ (float)(x0 + w / 2), (float)(y0 + h - 30) });

            if( ImGui::Button( "Export", ImVec2( font_size * 8.f, 0 ) ) )
            {
                apply();
                if (!last_points && !_device_pc_host_points)
                    error_message = "No depth data available";
                else
                {
                    auto curr_exporter = exporters.find(tab);
                    if (curr_exporter == exporters.end()) // every tab should have a corresponding exporter
                        error_message = "Exporter not implemented";
                    else if (auto ret = file_dialog_open(save_file, curr_exporter->second.filters.data(), NULL, NULL))
                    {
                        frame tex;
                        if (last_points && selected_tex_source_uid >= 0 && streams.find(selected_tex_source_uid) != streams.end())
                        {
                            tex = streams[selected_tex_source_uid].texture->get_last_frame(true);
                            if (tex) ppf.update_texture(tex);
                        }

                        std::string fname(ret);
                        if (!ends_with(rsutils::string::to_lower(fname), curr_exporter->second.extension)) fname += curr_exporter->second.extension;

                        std::unique_ptr<rs2::filter> exporter;
                        if (tab == export_type::ply)
                            exporter = std::unique_ptr<rs2::filter>(new rs2::save_to_ply(fname));
                        rs2::frame data;
                        if (last_points)
                            data = frameset_alloc.process(last_points);
                        else
                        {
                            // HKR cloud with the texture it is drawn with
                            if (!_device_pc_frameset_maker)
                                _device_pc_frameset_maker = std::make_shared< rs2::filter >( [this]( rs2::frame f, rs2::frame_source & src )
                                {
                                    if( _device_pc_tex_frame )
                                        src.frame_ready( src.allocate_composite_frame( { _device_pc_tex_frame, f } ) );
                                    else
                                        src.frame_ready( f );
                                } );
                            data = _device_pc_frameset_maker->process(_device_pc_host_points);
                        }

                        for (auto& option : curr_exporter->second.options)
                        {
                            exporter->set_option(option.first, static_cast<float>(option.second));
                        }

                        export_frame(fname, std::move(exporter), *not_model, data);
                    }
                }
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered())
            {
                RsImGui::CustomTooltip("%s", "Save settings and export file");
            }
            ImGui::SameLine();
            if( ImGui::Button( "Cancel", ImVec2( font_size * 8.f, 0 ) ) )
            {
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::IsItemHovered())
            {
                RsImGui::CustomTooltip("%s", "Close window without saving any changes to the settings");
            }

            ImGui::PopStyleColor(3);
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor(3);
    }

    bool big_button(bool* status,
        ux_window& win,
        float x, float y,
        const char* icon,
        const char* label,
        bool dropdown,
        bool enabled,
        const char* description,
        ImVec4 text_color = light_grey
        )
    {
        auto disabled = !enabled;
        auto font = win.get_font();
        auto large_font = win.get_large_font();
        float font_size = (float)win.get_font_size();

        bool hovered = false;
        bool clicked = false;

        if (!disabled)
        {
            if (*status)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, light_blue);
            }
            else
            {
                ImGui::PushStyleColor(ImGuiCol_Text, text_color);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, text_color);
            }
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Text, header_color);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, header_color);
        }

        float button_width = font_size * 3.8f;

        ImGui::SetCursorPos( { x, y } );
        ImGui::PushFont(large_font);
        clicked = clicked || ImGui::Button( icon, { button_width, 50 } );
        ImGui::PopFont();
        hovered = hovered || ImGui::IsItemHovered();

        ImGui::SetCursorPos( { x + button_width - font_size, y } );
        ImGui::PushFont(font);
        if (dropdown)
        {
            clicked = clicked || ImGui::Button(textual_icons::chevron_down, { font_size, 55 } );
            hovered = hovered || ImGui::IsItemHovered();
        }

        ImGui::SetCursorPos( { x, y + 35 } );
        clicked = clicked || ImGui::Button( label, { button_width, 20 } );
        ImGui::PopFont();
        hovered = hovered || ImGui::IsItemHovered();

        if (hovered)
        {
            win.link_hovered();
            RsImGui::CustomTooltip("%s", description);
        }

        if (clicked && !disabled)
        {
            *status = !(*status);
        }

        ImGui::PopStyleColor(2);

        return clicked && !disabled;
    }

    // Get both font and large_font for the export pop-up
    void viewer_model::show_3dviewer_header(ux_window& win, rs2::rect stream_rect, bool& paused, std::string& error_message)
    {
        auto font = win.get_font();
        auto large_font = win.get_large_font();

        // Draw pose header if pose stream exists
        bool pose_render = false;

        for (auto&& s : streams)
        {
            if (s.second.is_stream_visible() &&
                s.second.profile.stream_type() == RS2_STREAM_POSE)
            {
                pose_render = true;
                break;
            }
        }

        // Initialize selected_labeled_points_source_uid for clearing it when needed
        init_labeled_points_uid();

        // Initialize and prepare depth and texture sources
        auto const depth_sources_count = init_depth_uid();

        int selected_tex_source = 0;
        std::vector<std::string> tex_sources_str;
        std::vector<int> tex_sources;
        std::vector<rs2::stream_profile> tex_profiles;
        int i = 0;
        for (auto&& s : streams)
        {
            if (s.second.is_stream_visible() && ! s.second.passive &&
                (s.second.profile.stream_type() == RS2_STREAM_COLOR ||
                 s.second.profile.stream_type() == RS2_STREAM_INFRARED ||
                 s.second.profile.stream_type() == RS2_STREAM_CONFIDENCE ||
                 s.second.profile.stream_type() == RS2_STREAM_DEPTH ||
                 s.second.profile.stream_type() == RS2_STREAM_FISHEYE ||
                 s.second.profile.stream_type() == RS2_STREAM_POINT_CLOUD ||
                 s.second.profile.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD))
            {
                auto profile_unique_id = s.second.profile.unique_id();
                auto stream_origin_iter = streams_origin.find(profile_unique_id);
                auto profile_found = stream_origin_iter != streams_origin.end();

                // Depth textures only its own points: another depth stream's pixels (e.g. device-aligned depth) mean nothing there
                if( s.second.profile.stream_type() == RS2_STREAM_DEPTH
                    && ( ! profile_found || stream_origin_iter->second != selected_depth_source_uid ) )
                    continue;

                if( selected_tex_source_uid == -1 && selected_depth_source_uid != -1 )
                {
                    if( profile_found && streams.find(stream_origin_iter->second ) != streams.end() )
                    {
                        selected_tex_source_uid = streams_origin[profile_unique_id];
                    }
                }
                if( ( profile_found && stream_origin_iter->second == selected_tex_source_uid ) )
                {
                    selected_tex_source = i;
                }

                if( profile_found )
                {
                    // The texture source shall always refer to the raw (original) streams
                    tex_sources.push_back(streams_origin[profile_unique_id]);
                    tex_profiles.push_back(s.second.profile);

                    auto dev_name = s.second.dev ? s.second.dev->dev.get_info(RS2_CAMERA_INFO_NAME) : "Unknown";
                    // Same name as the stream's tile, so raw and device-aligned depth can be told apart
                    std::string stream_name = viewer_stream_name( s.second.profile.stream_name() );
                    if (s.second.profile.stream_type() == RS2_STREAM_POINT_CLOUD)
                        stream_name += s.second.profile.format() == RS2_FORMAT_XYZRGB32F ? " (colors)" : " (depth colors)";
                    else if (s.second.profile.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
                        stream_name += " (labels)";
                    tex_sources_str.push_back( rsutils::string::from() << dev_name << " " << stream_name );

                    i++;
                }
            }
        }

        for (int i = 0; i < tex_sources.size(); i++)
        {
            auto id = tex_sources[i];
            auto it = std::find(begin(last_tex_sources), end(last_tex_sources), id);
            if( selected_tex_source_uid == -1 && tex_profiles[i].stream_type() == RS2_STREAM_INFRARED )
                selected_tex_source_uid = id;  // nothing selected: IR textures the cloud, whichever starts first
            if (it == last_tex_sources.end())
            {
                // Don't auto-switch to IR stream, to depth (when the source changes it would override the user's texture),
                // nor to the device cloud's own depth colors
                if (tex_profiles[i].format() != RS2_FORMAT_Y8
                    && tex_profiles[i].stream_type() != RS2_STREAM_DEPTH
                    && tex_profiles[i].stream_type() != RS2_STREAM_POINT_CLOUD
                    && tex_profiles[i].stream_type() != RS2_STREAM_LABELED_POINT_CLOUD)
                    selected_tex_source_uid = id;
                texture_update_time = glfwGetTime();
            }
        }
        last_tex_sources = tex_sources;

        // A depth texture follows the source when it changes - the previous depth stream is no longer a choice
        auto tex_it = streams.find( selected_tex_source_uid );
        if( tex_it != streams.end() && tex_it->second.profile.stream_type() == RS2_STREAM_DEPTH
            && selected_depth_source_uid != -1 && selected_tex_source_uid != selected_depth_source_uid )
            selected_tex_source_uid = selected_depth_source_uid;

        const auto top_bar_height = 60.f;

        ImGui::PushFont(font);
        ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::PushStyleColor(ImGuiCol_Button, header_window_bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, header_window_bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, header_window_bg);

        std::string label = "header of 3dviewer";

        ImGui::GetWindowDrawList()->AddRectFilled({ stream_rect.x, stream_rect.y },
                     { stream_rect.x + stream_rect.w, stream_rect.y + top_bar_height }, ImColor(sensor_bg));

        ImGui::SetCursorPos({ 0, 0 });
        auto cursor = ImGui::GetCursorScreenPos();

        float left = 5.f;
        float button_width = win.get_font_size() * 3.8f;

        const auto has_stream = tex_sources_str.size() && depth_sources_count;
        // HKR clouds (PCL, LPCL): no host Depth needed for pause or texture
        const bool has_hkr_cloud = bool( last_device_points ) || bool( last_labeled_points );
        const bool can_pause = has_stream || has_hkr_cloud;
        const bool can_texture = has_stream || ( has_hkr_cloud && tex_sources_str.size() );

        // ------------ Pause Stream    --------------

        if (paused)
        {
            bool active = true;
            if (big_button(&active, win, 5 + left, 0, textual_icons::play, "Resume", false, can_pause, "Resume streaming"))
            {
                for(auto&& s : streams)
                    if (s.second.dev) s.second.dev->resume();
                paused = false;
            }
        }
        else
        {
            bool active = false;
            if (big_button(&active, win, 5 + left, 0, textual_icons::pause, "Pause", false, can_pause, "Pause streaming"))
            {
                for(auto&& s : streams)
                    if (s.second.dev) s.second.dev->pause();
                paused = true;
            }
        }
        left += button_width;

        // ------------ Reset Viewport ---------------

        bool default_view = (pos - float3{ 0.f, 0.f, -1.f }).length() < 0.001f &&
                            (target - float3{ 0.f, 0.f, 0.f }).length() < 0.001f;
        bool active = false;
        if (big_button(&active, win, 5 + left, 0, textual_icons::rotate, "Reset", false, !default_view, "Reset 3D viewport to initial state"))
        {
            reset_camera();
        }

        left += button_width;

        // ------------    Lock Mode  ---------------

        if (synchronization_enable)
        {
            bool active = true;
            if (big_button(&active, win, 5 + left, 0, textual_icons::lock, "Unlock", false,
                support_non_syncronized_mode && has_stream, "Unlock texture data from pointcloud"))
            {
                synchronization_enable = false;
            }
        }
        else
        {
            bool active = false;
            if (big_button(&active, win, 5 + left, 0, textual_icons::unlock, "Lock", false,
                support_non_syncronized_mode && has_stream, "Lock pointcloud and texture data together"))
            {
                synchronization_enable = true;
            }
        }
        left += button_width + 10;

        ImGui::GetWindowDrawList()->AddLine({ cursor.x + left - 1, cursor.y + 5 },
            { cursor.x + left - 1, cursor.y + top_bar_height - 5 }, ImColor(grey));

        // ------------ Depth Selection --------------

        const auto source_selection_popup = "Source Selection";
        if (big_button(&select_3d_source, win, left, 0, textual_icons::cube,
                       "Source", true,
                       has_stream,
                       "List of available 3D data sources"))
        {
            ImGui::OpenPopup(source_selection_popup);
        }

        ImGui::PushStyleColor(ImGuiCol_Text, black);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, almost_white_bg);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::SetNextWindowPos({ cursor.x + left + 5, cursor.y + 60 });
        if (ImGui::BeginPopup(source_selection_popup))
        {
            select_3d_source = true;

            i = 0;
            for (auto&& s : streams)
            {
                if (s.second.is_stream_visible() && ! s.second.passive &&
                    s.second.texture->get_last_frame() &&
                    s.second.profile.stream_type() == RS2_STREAM_DEPTH)
                {
                    // Labeled and matched to the selection here, in the same pass, so an entry names the stream it selects
                    auto stream_origin_iter = streams_origin.find(s.second.profile.unique_id());
                    auto dev_name = s.second.dev ? s.second.dev->dev.get_info(RS2_CAMERA_INFO_NAME) : "Unknown";
                    std::string label = rsutils::string::from() << dev_name << " " << viewer_stream_name( s.second.profile.stream_name() );
                    std::string id = rsutils::string::from() << label << "##DepthSource-" << i;

                    bool selected = stream_origin_iter != streams_origin.end() && stream_origin_iter->second == selected_depth_source_uid;
                    if (ImGui::MenuItem(id.c_str(), nullptr, &selected))
                    {
                        if (selected)
                        {
                            if( stream_origin_iter != streams_origin.end() )
                                selected_depth_source_uid = stream_origin_iter->second;
                        }
                    }
                    i++;
                }
            }

            ImGui::EndPopup();
        }
        else
        {
            select_3d_source = false;
        }
        left += button_width + 20;

        // ------------ Texture Selection --------------

        auto t = single_wave(float(glfwGetTime() - texture_update_time) * 2);
        ImVec4 text_color = light_grey * (1.f - t) + light_blue * t;

        const auto tex_selection_popup = "Tex Selection";
        if (big_button(&select_tex_source, win, left, 0, textual_icons::palette,
                       "Texture", true,
                       can_texture,
                       "List of available texture sources", text_color))
        {
            ImGui::OpenPopup(tex_selection_popup);
        }

        ImGui::SetNextWindowPos({ cursor.x + left + 5, cursor.y + 60 });
        if (ImGui::BeginPopup(tex_selection_popup))
        {
            select_tex_source = true;

            for (int i = 0; i < tex_sources_str.size(); i++)
            {
                std::string id = rsutils::string::from() << tex_sources_str[i] << "##TexSource-" << i;

                bool selected = i == selected_tex_source;
                if (ImGui::MenuItem(id.c_str(), nullptr, &selected))
                {
                    if (selected)
                    {
                        selected_tex_source_uid = tex_sources[i];
                    }
                }
            }

            ImGui::EndPopup();
        }
        else
        {
            select_tex_source = false;
        }

        left += button_width + 20;

        // ------------ Shader Selection --------------
        const auto shader_selection_popup = "Shading Selection";
        if (big_button(&select_shader_source, win, left, 0, textual_icons::adjust,
                       "Shading", true, true,
                       "List of available shading modes"))
        {
            ImGui::OpenPopup(shader_selection_popup);
        }

        ImGui::SetNextWindowPos({ cursor.x + left + 5, cursor.y + 60 });
        if (ImGui::BeginPopup(shader_selection_popup))
        {
            select_shader_source = true;

            bool selected = selected_shader == shader_type::points;
            if (ImGui::MenuItem("Raw Point-Cloud", nullptr, &selected))
            {
                if (selected) selected_shader = shader_type::points;
            }

            selected = selected_shader == shader_type::flat;
            if (ImGui::MenuItem("Flat-Shaded Mesh", nullptr, &selected))
            {
                if (selected) selected_shader = shader_type::flat;
            }

            selected = selected_shader == shader_type::diffuse;
            if (ImGui::MenuItem("With Diffuse Lighting", nullptr, &selected, glsl_available))
            {
                if (selected) selected_shader = shader_type::diffuse;
            }

            ImGui::EndPopup();
        }
        else
        {
            select_shader_source = false;
        }
        left += button_width + 20;

        //-----------------------------

        ImGui::PopStyleColor(4);

        ImGui::GetWindowDrawList()->AddLine({ cursor.x + left - 1, cursor.y + 5 },
            { cursor.x + left - 1, cursor.y + top_bar_height - 5 }, ImColor(grey));

        // -------------------- Measure ----------------

        std::string measure_tooltip = "Measure distance between points\nHold shift to connect more than 2 points and measure area";
        if (!glsl_available) measure_tooltip += "\nRequires GLSL acceleration! \nEnable 2 checkboxes in Settings - Performance:  \n- Use GLSL for Rendering \n- Use GLSL for Processing ";
        if (_measurements.is_enabled())
        {
            bool active = true;
            if (big_button(&active, win, 5 + left, 0, textual_icons::ruler, "Measure", false, glsl_available, measure_tooltip.c_str()))
            {
                _measurements.disable();
            }
        }
        else
        {
            bool active = false;
            if (big_button(&active, win, 5 + left, 0, textual_icons::ruler, "Measure", false, glsl_available, measure_tooltip.c_str()))
            {
                _measurements.enable();
            }
        }
        left += button_width;

        // -------------------- Export ------------------

        static config_file temp_cfg;
        set_export_popup(large_font, font, stream_rect, error_message, temp_cfg);

        active = false;
        if (big_button(&active, win, 5 + left, 0, textual_icons::save, "Export", false, last_points || _device_pc_host_points, "Export 3D model to 3rd-party application"))
        {
            _measurements.disable();
            temp_cfg = config_file::instance();
            ImGui::OpenPopup("Export");
        }

        left += button_width;

        // -------------------- Pose camera ------------------

        if( pose_render )
        {
            if( big_button( &show_pose_frustum, win, 5 + left, 0, textual_icons::video_camera, "FOV", false, true,
                            "Show or hide the camera field of view" ) )  // the button flips the flag itself
                config_file::instance().set( configurations::viewer::show_pose_frustum, show_pose_frustum );
            left += button_width;
        }

        //-----------------------------
        // -------------------- LPC Settings ----------------
        if (last_labeled_points)
        {
            ImGui::GetWindowDrawList()->AddLine({ cursor.x + left - 1, cursor.y + 5 },
                { cursor.x + left - 1, cursor.y + top_bar_height - 5 }, ImColor(grey));

            left += 10;

            // -------------------- LPC Points Size ----------------
            const auto lpc_popup = "LPC Draw";
            if (big_button(&select_lpc_point_size, win, left, 0, textual_icons::grid_6,
                "Point Size", true, true,
                "Labeled PCL"))
            {
                ImGui::OpenPopup(lpc_popup);
            }

            ImGui::SetNextWindowPos({ cursor.x + left + 5, cursor.y + 60 });
            if (ImGui::BeginPopup(lpc_popup))
            {
                select_lpc_point_size = true;

                bool selected = selected_lpc_points_size == lpc_points_size::lpc_small;
                if (ImGui::MenuItem("Small", nullptr, &selected))
                {
                    if (selected) selected_lpc_points_size = lpc_points_size::lpc_small;
                }

                selected = selected_lpc_points_size == lpc_points_size::lpc_medium;
                if (ImGui::MenuItem("Medium", nullptr, &selected))
                {
                    if (selected) selected_lpc_points_size = lpc_points_size::lpc_medium;
                }

                selected = selected_lpc_points_size == lpc_points_size::lpc_large;
                if (ImGui::MenuItem("Large", nullptr, &selected))
                {
                    if (selected) selected_lpc_points_size = lpc_points_size::lpc_large;
                }
                config_file::instance().set(configurations::viewer::lpc_point_size, static_cast<int>(selected_lpc_points_size));
                ImGui::EndPopup();
            }
            else
            {
                select_lpc_point_size = false;
            }
            left += 80;

            auto lpc_stream = streams.find(last_labeled_points.get_profile().unique_id());
            if (lpc_stream != streams.end() && lpc_stream->second.dev && lpc_stream->second.dev->safety_camera
                && big_button(&show_safety_zones_3d, win, left, 0, textual_icons::draw_polygon,
                    "S. Zones", false, true,
                    "Show/hide Safety Zones"))
                config_file::instance().set(configurations::viewer::show_safety_zones_3d, show_safety_zones_3d);
        }


        ImGui::PopStyleColor(5);


        ImGui::PopFont();
    }

    void viewer_model::check_permissions()
    {
#ifdef __linux__

        if (directory_exists("/etc/udev/rules.d") || directory_exists("/lib/udev/rules.d/"))
        {
            const std::string udev_rules_man("/etc/udev/rules.d/99-realsense-libusb.rules");
            std::string udev_rules_deb("/lib/udev/rules.d/99-realsense-libusb.rules");
            std::ifstream f_man(udev_rules_man);
            std::ifstream f_deb(udev_rules_deb);
            if (!f_deb.good())
            {
                // Debian packages before the D555 IMU fix installed the rules under this name
                udev_rules_deb = "/lib/udev/rules.d/60-librealsense2-udev-rules.rules";
                f_deb.clear();
                f_deb.open(udev_rules_deb);
            }

            std::string message = "UDEV-Rules permissions configuration \n for RealSense devices.`\n"
                        "Missing/outdated UDEV-Rules will cause 'Permissions Denied' errors\nunless the application is running under 'sudo' (not recommended)\n"
                        "In case of Debians use: \n"
                        "sudo apt-get upgrade/install librealsense2-udev-rules\n"
                        "To manually install UDEV-Rules in terminal run:\n"
                        "$ sudo cp ~/.99-realsense-libusb.rules /etc/udev/rules.d/99-realsense-libusb.rules && sudo udevadm control --reload-rules && udevadm trigger\n";

            bool create_file = false;

            if(!(f_man.good() || f_deb.good()))
            {
                message = "RealSense UDEV-Rules are missing!\n" + message;
                auto n = not_model->add_notification({ message,
                     RS2_LOG_SEVERITY_WARN,
                     RS2_NOTIFICATION_CATEGORY_COUNT });
                create_file = true;

                n->enable_complex_dismiss = true;
                n->delay_id = "missing-udev";
                if (n->is_delayed()) n->dismiss(true);
            }
            else
            {
                std::ifstream f;
                std::string udev_fname;
                if(f_man.good())
                {
                    if (f_deb.good())
                    {
                        std::string duplicates = "Multiple realsense udev-rules were found! :\n1:" + udev_rules_man
                                    + "\n2: " + udev_rules_deb+ "\nMake sure to remove redundancies!";
                        auto n = not_model->add_notification({ duplicates,
                             RS2_LOG_SEVERITY_WARN,
                             RS2_NOTIFICATION_CATEGORY_COUNT });
                        n->enable_complex_dismiss = true;
                        n->delay_id = "multiple-udev";
                        if (n->is_delayed()) n->dismiss(true);
                    }
                    f.swap(f_man);
                    udev_fname = udev_rules_man;
                    create_file = true;
                }
                else
                {
                    f.swap(f_deb);
                    udev_fname = udev_rules_deb;
                }

                const std::string str((std::istreambuf_iterator<char>(f)),
                                 std::istreambuf_iterator<char>());

                // The generated array 'realsense_udev_rules' is not NUL-terminated...
                std::string tmp = std::string(realsense_udev_rules, sizeof(realsense_udev_rules));
                tmp.erase(tmp.find_last_of("\n") + 1);
                const std::string udev = tmp;
                float udev_file_ver{0}, built_in_file_ver{0};

                // The udev-rules file shall start with version token expressed as ##Version=xx.yy##
                std::regex udev_ver_regex("^##Version=(\\d+\\.\\d+)##");
                std::smatch match;

                if (std::regex_search(udev.begin(), udev.end(), match, udev_ver_regex))
                    built_in_file_ver = std::stof(std::string(match[1]));

                if (std::regex_search(str.begin(), str.end(), match, udev_ver_regex))
                    udev_file_ver = std::stof(std::string(match[1]));

                if (built_in_file_ver > udev_file_ver)
                {
                    std::stringstream s;
                    s << "RealSense UDEV-Rules file:\n " << udev_fname <<"\n is not up-to date! Version " << built_in_file_ver << " can be applied\n";
                    auto n = not_model->add_notification({
                        s.str() + message,
                        RS2_LOG_SEVERITY_WARN,
                        RS2_NOTIFICATION_CATEGORY_COUNT });

                    n->enable_complex_dismiss = true;
                    n->delay_id = "udev-version";
                    if (n->is_delayed()) n->dismiss(true);
                }
            }

            if (create_file)
            {
                std::string tmp_filename
                    = rsutils::os::get_special_folder( rsutils::os::special_folder::app_data )  // ~/.
                    + "99-realsense-libusb.rules";

                std::ofstream out(tmp_filename.c_str());
                std::string tmp = std::string(realsense_udev_rules, sizeof(realsense_udev_rules));
                out << tmp;
                out.close();
            }
        }

        // NVIDIA Jetson: hint the user when the viewer cannot benefit from CUDA acceleration.
        // /etc/nv_tegra_release is the canonical L4T marker for Jetson platforms.
        // Compile-time (RS2_USE_CUDA) and runtime (rs2_is_cuda_available) are kept separate:
        // a CUDA-enabled build whose runtime fails to initialize (e.g. broken/mismatched CUDA
        // stack) must not be told to "rebuild with CUDA" — the real problem is at runtime.
        if (std::ifstream("/etc/nv_tegra_release").good())
        {
#ifdef RS2_USE_CUDA
            // Built with CUDA. If the runtime cannot enumerate a GPU, surface a runtime-stack hint.
            if (!rsutils::rs2_is_cuda_available())
            {
                std::string message = "Running on NVIDIA Jetson and realsense-viewer was built with CUDA,\n"
                    "but the CUDA runtime failed to initialize (no GPU device reported).\n"
                    "Check the CUDA driver/library stack on this device;\n"
                    "see the SDK log for the cudaGetDeviceCount error.";
                auto n = not_model->add_notification({ message,
                     RS2_LOG_SEVERITY_WARN,
                     RS2_NOTIFICATION_CATEGORY_COUNT });
                n->enable_complex_dismiss = true;
                n->delay_id = "jetson-cuda-runtime-init-failed";
                n->width = 400;  // wider than default 320 so the message is not truncated
                if (n->is_delayed()) n->dismiss(true);
            }
            // else: built with CUDA + GPU available -> silent (case 4)
#else
            // Built without CUDA: distinguish "runtime not installed" from "runtime installed but unused".
            // /usr/local/cuda is the canonical L4T / JetPack install location for the CUDA runtime
            // (normally a symlink to /usr/local/cuda-X.Y). A non-standard install will produce a
            // false-positive "install runtime" popup — acceptable for a startup hint.
            if (!directory_exists("/usr/local/cuda"))
            {
                std::string message = "Running on NVIDIA Jetson without the CUDA runtime installed.\n"
                    "For better performance, install the CUDA runtime via the NVIDIA JetPack SDK.";
                auto n = not_model->add_notification({ message,
                     RS2_LOG_SEVERITY_WARN,
                     RS2_NOTIFICATION_CATEGORY_COUNT });
                n->enable_complex_dismiss = true;
                n->delay_id = "jetson-cuda-runtime-missing";
                n->width = 400;  // wider than default 320 so the message is not truncated
                if (n->is_delayed()) n->dismiss(true);
            }
            else
            {
                std::string message = "Running on NVIDIA Jetson with the CUDA runtime installed,\n"
                    "but realsense-viewer is not using CUDA.\n"
                    "For better performance, rebuild librealsense with -DBUILD_WITH_CUDA=ON.";
                auto n = not_model->add_notification({ message,
                     RS2_LOG_SEVERITY_INFO,
                     RS2_NOTIFICATION_CATEGORY_COUNT });
                n->enable_complex_dismiss = true;
                n->delay_id = "jetson-cuda-not-used";
                n->width = 400;  // wider than default 320 so the message is not truncated
                if (n->is_delayed()) n->dismiss(true);
            }
#endif
        }

#endif
    }

    // Hide options from both the DQT and Viewer applications
    void viewer_model::hide_common_options()
    {
        _hidden_options.emplace(RS2_OPTION_STREAM_FILTER);
        _hidden_options.emplace(RS2_OPTION_STREAM_FORMAT_FILTER);
        _hidden_options.emplace(RS2_OPTION_STREAM_INDEX_FILTER);
        _hidden_options.emplace(RS2_OPTION_FRAMES_QUEUE_SIZE);
        _hidden_options.emplace(RS2_OPTION_NOISE_ESTIMATION);
        _hidden_options.emplace(RS2_OPTION_REGION_OF_INTEREST);
        _hidden_options.emplace(RS2_OPTION_READOUT_SHAPING);
        _hidden_options.emplace(RS2_OPTION_ENABLE_ALIGNED_DEPTH);  // drawn with the stream selection instead
        // Rendered as a "more" popup Selectable in device-model.cpp instead of a sensor
        // control, so it doesn't need to appear in the sensor's Controls tree.
        _hidden_options.emplace(RS2_OPTION_SENSORS_CONFIG_MODE);
    }

    void viewer_model::update_configuration(config_file* new_cfg)
    {
        if (new_cfg)
            config_file::instance() = *new_cfg;
        rs2_error* e = nullptr;
        auto version = rs2_get_api_version(&e);
        if (e) rs2::error::handle(e);

        int saved_version = config_file::instance().get_or_default(
            configurations::viewer::sdk_version, 0);

        // Great the user once upon upgrading to a new version
        if (version > saved_version)
        {
            auto n = std::make_shared<version_upgrade_model>(version);
            not_model->add_notification(n);

            config_file::instance().set(configurations::viewer::sdk_version, version);
        }

        continue_with_current_fw = config_file::instance().get_or_default(
            configurations::viewer::continue_with_current_fw, false);

        is_3d_view = config_file::instance().get_or_default(
            configurations::viewer::is_3d_view, true);

        show_pose_frustum = config_file::instance().get_or_default(
            configurations::viewer::show_pose_frustum, false);

        // Re-read on every settings reload too, so Restore Defaults / Import Settings apply to the pane
        _panel_width_pref = config_file::instance().get_or_default(
            configurations::viewer::panel_width, default_panel_width);

        if (bool measurement_enabled = config_file::instance().get_or_default(
            configurations::viewer::is_measuring, false))
            _measurements.enable();

        _measurements.log_function = [this](std::string message) { not_model->add_log(message); };
        _measurements.is_metric = [this]() { return metric_system; };

        glsl_available = config_file::instance().get(
            configurations::performance::glsl_for_rendering);

        occlusion_invalidation = config_file::instance().get_or_default(
            configurations::performance::occlusion_invalidation, true);

        ground_truth_r = config_file::instance().get_or_default(
            configurations::viewer::ground_truth_r, 1200);

        selected_shader = (shader_type)config_file::instance().get_or_default(
            configurations::viewer::shading_mode, 2);

#ifdef BUILD_EASYLOGGINGPP
        auto min_severity = (rs2_log_severity)config_file::instance().get_or_default(
            configurations::viewer::log_severity, 2);

        if( ! _disable_log_to_console )
        {
            if( config_file::instance().get_or_default(
                configurations::viewer::log_to_console, false ) )
            {
                rs2::log_to_console( min_severity );
            }
            else
            {
                rs2::log_to_console( RS2_LOG_SEVERITY_NONE );
            }
        }
        if (config_file::instance().get_or_default(
            configurations::viewer::log_to_file, false))
        {
            std::string filename = config_file::instance().get(
                configurations::viewer::log_filename);

            rs2::log_to_file(min_severity, filename.c_str());
        }
#endif

        show_skybox = config_file::instance().get_or_default(
            configurations::performance::show_skybox, true);

        selected_lpc_points_size = static_cast<lpc_points_size>(config_file::instance().get_or_default(
            configurations::viewer::lpc_point_size, static_cast<int>(lpc_points_size::lpc_small)
        ));

        show_safety_zones_3d = config_file::instance().get_or_default(
            configurations::viewer::show_safety_zones_3d, true
        );
    }



    viewer_model::viewer_model( context & ctx_, bool disable_log_to_console )
        : ppf( *this )
        , ctx( ctx_ )
        , frameset_alloc( this )
        , synchronization_enable( true )
        , synchronization_enable_prev_state(true)
        , _support_ir_reflectivity( false )
        , _disable_log_to_console( disable_log_to_console )
    {

        syncer = std::make_shared<syncer_model>();
        updates = std::make_shared<updates_model>();
        reset_camera();
        not_model->add_log( rsutils::string::from() << "librealsense version: " << RS2_API_FULL_VERSION_STR << "\n" );

        update_configuration();

        check_permissions();
        export_model exp_model = export_model::make_exporter("PLY", ".ply", "Polygon File Format (PLY)\0*.ply\0");
        exporters.insert(std::pair<export_type, export_model>(export_type::ply, exp_model));

        hide_common_options(); // hide this options from both Viewer and DQT applications
    }

    void viewer_model::gc_streams()
    {
        std::lock_guard<std::mutex> lock(streams_mutex);
        std::vector<int> streams_to_remove;
        for (auto&& kvp : streams)
        {
            if (!kvp.second.is_stream_visible() &&
                !is_stream_streaming(kvp.first))
            {
                if (kvp.first == selected_depth_source_uid)
                {
                    ppf.depth_stream_active = false;
                }
                streams_to_remove.push_back(kvp.first);
            }
        }
        for (auto&& i : streams_to_remove) {
            passive_streams.erase(i);

            if(selected_depth_source_uid == i)
            {
                last_points = points();
                selected_depth_source_uid = -1;
            }

            if (selected_labeled_points_source_uid == i)
            {
                last_labeled_points = labeled_points();
            }

            if (last_device_points && last_device_points.get_profile().unique_id() == i)
            {
                last_device_points = rs2::frame();
            }

            if (selected_tex_source_uid == i)
            {
                last_texture.reset();
                selected_tex_source_uid = -1;
            }
            _gpu_ruler_samples.erase( i );
            streams.erase(i);
        }
        {
            std::lock_guard< std::mutex > lock( ppf.frames_queue_mutex );
            for( auto i : streams_to_remove )
                ppf.frames_queue.erase( i );
        }

        // The depth source can stop and other streams stream (e.g. color or IR only), in which case its stream model
        // is not removed above. Drop the point cloud it produced, otherwise the 3D view keeps rendering that stale
        // geometry - now textured by whichever stream is still alive.
        if (last_points)
        {
            bool depth_source_streaming = false;
            auto depth_it = streams.find(selected_depth_source_uid);
            if (depth_it != streams.end() && depth_it->second.dev)
            {
                auto& sub = *depth_it->second.dev;
                auto enabled_it = sub.stream_enabled.find(selected_depth_source_uid);
                depth_source_streaming = sub.is_paused()
                    || (sub.streaming && enabled_it != sub.stream_enabled.end() && enabled_it->second);
            }

            if (!depth_source_streaming)
            {
                last_points = points();
                ppf.depth_stream_active = false;
            }
        }

        // Labeled point cloud: once its stream stops, the next start switches to 3D again
        if (_lpcl_active && !is_streaming(RS2_STREAM_LABELED_POINT_CLOUD))
            _lpcl_active = false;
        // Occupancy grid: same, its next start switches to 2D again
        if (_occupancy_active && !is_streaming(RS2_STREAM_OCCUPANCY))
            _occupancy_active = false;

        // Same for the device point cloud: once its stream stops (e.g. switching to the host cloud), drop the
        // last frame, otherwise the 3D view keeps drawing it behind whatever streams next.
        if (last_device_points)
        {
            const int uid = last_device_points.get_profile().unique_id();
            auto origin_it = streams_origin.find(uid);
            const int key = origin_it != streams_origin.end() ? origin_it->second : uid;

            if (!is_stream_streaming(key))
            {
                last_device_points = rs2::frame();
                _device_pc_colors = rs2::frame();
                _device_pc_host_points = points();
                _device_pc_frame_number = 0;
                _device_pc_timestamp = 0.;
                _device_pc_tex_uid = -1;
                _device_pc_tex_frame = rs2::frame();
            }
        }
    }

    bool rs2::viewer_model::is_option_skipped(rs2_option opt) const
    {
        return (_hidden_options.find(opt) != _hidden_options.end());
    }

    void rs2::viewer_model::disable_measurements()
    {
        _measurements.disable();
    }

    void rs2::viewer_model::show_popup(const ux_window& window, const popup& p)
    {
        auto font_dynamic = window.get_font();

        RsImGui_ScopePushFont(font_dynamic);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, sensor_bg);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 10));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 1);

        ImGui::SetNextWindowSize({520, 180});

        ImGui::OpenPopup(p.header.c_str());

        if (ImGui::BeginPopupModal(p.header.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::PushStyleColor(ImGuiCol_Button, transparent);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, transparent);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, transparent);
            ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);

            p.custom_command();

            ImGui::EndPopup();
        }

        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
    }

    void viewer_model::popup_if_error(const ux_window& window, std::string& message)
    {
        if (message == "")
            return;

        // The list of errors the user asked not to show again:
        static std::set<std::string> errors_not_to_show;
        static bool dont_show_this_error = false;
        auto simplify_error_message = [](const std::string& s) {
            std::regex e("\\b(0x)([^ ,]*)");
            return std::regex_replace(s, e, "address");
        };

        auto it = std::find_if(_active_popups.begin(), _active_popups.end(), [&](const popup& p) { return message == p.message; });
        if (it != _active_popups.end())
            return;

        auto simplified_error_message = simplify_error_message(message);
        if (errors_not_to_show.count(simplified_error_message))
        {
            not_model->add_notification({ message,
                RS2_LOG_SEVERITY_ERROR,
                RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR });
            return;
        }

        std::string header = std::string(textual_icons::exclamation_triangle) + " Oops, something went wrong!";

        auto custom_command = [&]()
        {
            auto msg = _active_popups.front().message;

            // Wrap the text to feet the error pop-up window
            std::string wrapped_msg;
            try
            {
                auto trimmed_msg = rsutils::string::trim_newlines(msg);
                wrapped_msg = utilities::imgui::wrap(trimmed_msg, 500);
            }
            catch (...)
            {
                wrapped_msg = msg; // Revert to original text on wrapping failure
                not_model->output.add_log( RS2_LOG_SEVERITY_WARN,
                                           __FILE__,
                                           __LINE__,
                                           "Wrapping of error message text failed!" );
            }

            ImGui::Text("RealSense error calling:");
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, regular_blue);
            ImGui::InputTextMultiline("##error", const_cast<char*>(wrapped_msg.c_str()),
                msg.size() + 1, { 500,95 }, ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_ReadOnly);
            ImGui::PopStyleColor();

            //ImGui::SetCursorPos({ 10, 130 });
            ImGui::PopStyleColor(5);

            if (ImGui::Button("OK", ImVec2(120, 0)))
            {
                if (dont_show_this_error)
                {
                    errors_not_to_show.insert(simplify_error_message(msg));
                }
                ImGui::CloseCurrentPopup();
                _active_popups.erase(_active_popups.begin());
                dont_show_this_error = false;
            }

            ImGui::SameLine();
            ImGui::Checkbox("Don't show this error again", &dont_show_this_error);
        };

        popup p = {header, message, custom_command };
        _active_popups.push_back(p);
    }

    std::vector<uint8_t> read_fw_file(std::string file_path)
    {
        std::vector<uint8_t> rv;

        std::ifstream file(file_path, std::ios::in | std::ios::binary | std::ios::ate);
        if (file.is_open())
        {
            rv.resize(file.tellg());

            file.seekg(0, std::ios::beg);
            file.read((char*)rv.data(), rv.size());
            file.close();
        }

        return rv;
    }

    void rs2::viewer_model::popup_firmware_update_progress(const ux_window& window, const float progress)
    {
        std::string header = "Firmware update in progress";
        std::stringstream message;
        message << std::endl << "Progress: " << (int)(progress *  100.0) << " [%]";

        auto custom_command = [&]()
        {
            ImGui::SetCursorPos({ 10, 100 });
            ImGui::PopStyleColor(5);


            ImGui::ProgressBar(progress, { 300 , 25 }, "Firmware update");
        };

        popup p = { header, message.str(), custom_command };
        _active_popups.push_back(p);
    }

    void viewer_model::show_icon(ImFont* font_18, const char* label_str, const char* text, int x, int y, int id,
        const ImVec4& text_color, const std::string& tooltip)
    {
        RsImGui_ScopePushFont(font_18);

        std::string label = rsutils::string::from() << label_str << id;

        ImGui::SetCursorScreenPos({(float)x, (float)y});
        ImGui::PushStyleColor(ImGuiCol_Text, text_color);
        ImGui::Text("%s", text);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered() && tooltip != "")
            RsImGui::CustomTooltip("%s", tooltip.c_str());

    }
    void viewer_model::show_paused_icon(ImFont* font_18, int x, int y, int id)
    {
        show_icon(font_18, "paused_icon", textual_icons::pause, x, y, id, white);
    }
    void viewer_model::show_recording_icon(ImFont* font_18, int x, int y, int id, float alpha_delta)
    {
        show_icon(font_18, "recording_icon", textual_icons::circle, x, y, id, from_rgba(255, 46, 54, static_cast<uint8_t>(alpha_delta * 255)));
    }

    void viewer_model::show_no_stream_overlay(ImFont* font_18, int min_x, int min_y, int max_x, int max_y)
    {
        ImGui::PushFont(font_18);

        auto pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos({ (min_x + max_x) / 2.f - 150, (min_y + max_y) / 2.f - 20 });

        ImGui::PushStyleColor(ImGuiCol_Text, sensor_header_light_blue);
        std::string text = rsutils::string::from() << "Nothing is streaming! Toggle " << textual_icons::toggle_off << " to start";
        ImGui::Text("%s", text.c_str());
        ImGui::PopStyleColor();

        ImGui::SetCursorScreenPos(pos);

        ImGui::PopFont();
    }

    void viewer_model::show_rendering_not_supported(ImFont* font_18, int min_x, int min_y, int max_x, int max_y, rs2_format format)
    {
        static rsutils::time::periodic_timer update_string(std::chrono::milliseconds(200));
        static int counter = 0;
        static std::string to_print;
        auto pos = ImGui::GetCursorScreenPos();

        ImGui::PushFont(font_18);
        ImGui::SetCursorScreenPos({ min_x + max_x / 2.f - 210, min_y + max_y / 2.f - 20 });
        ImGui::PushStyleColor(ImGuiCol_Text, yellowish);
        std::string text = rsutils::string::from() << textual_icons::exclamation_triangle;
        ImGui::Text("%s", text.c_str());
        ImGui::SetCursorScreenPos({ min_x + max_x / 2.f - 180, min_y + max_y / 2.f - 20 });
        text = rsutils::string::from() <<  " The requested format " << format << " is not supported for rendering  ";

        if (update_string)
        {
            to_print.clear();
            for (int i = 0; i < text.size(); i++)
                to_print += text[(i + counter) % text.size()];
            counter++;
        }

        ImGui::Text("%s", to_print.c_str());
        ImGui::PopStyleColor();

        ImGui::SetCursorScreenPos(pos);

        ImGui::PopFont();
    }

    void viewer_model::show_no_device_overlay(ImFont* font_18, int x, int y)
    {
        auto pos = ImGui::GetCursorScreenPos();
        ImGui::SetCursorScreenPos({ float(x), float(y) });

        ImGui::PushFont(font_18);
        ImGui::PushStyleColor(ImGuiCol_Text, from_rgba(0x70, 0x8f, 0xa8, 0xff));
        ImGui::Text("Connect a RealSense Camera\nor Add Source");
        ImGui::PopStyleColor();
        ImGui::PopFont();

        ImGui::SetCursorScreenPos(pos);
    }

    // Serial number of the camera a stream belongs to, used to key the saved tile arrangement
    static std::string stream_serial(const stream_model* sm)
    {
        if (sm && sm->dev && sm->dev->dev && sm->dev->dev.supports(RS2_CAMERA_INFO_SERIAL_NUMBER))
            return sm->dev->dev.get_info(RS2_CAMERA_INFO_SERIAL_NUMBER);
        return {};
    }

    // A stable per-camera identifier for a stream (type + index), so a saved arrangement can
    // be matched back to the same streams across sessions / re-attach.
    static std::string stream_descriptor(const stream_model* sm)
    {
        if (!sm) return {};
        return std::to_string(static_cast<int>(sm->profile.stream_type())) + "_" +
               std::to_string(sm->profile.stream_index()) + (sm->passive ? "_p" : "");
    }

    // The tile title bar is drawn in the reserved strip above the frame rect. The drag grab
    // area (and its drawn outline) extends upward by this much to include the title bar.
    static constexpr float TILE_HEADER_HEIGHT = 32.f;
    static rect tile_grab_rect(const rect& r)
    {
        return rect{ r.x, r.y - TILE_HEADER_HEIGHT, r.w, r.h + TILE_HEADER_HEIGHT };
    }

    // Generate streams layout, creates a grid-like layout with factor amount of columns.
    // The streams are assigned to cells column-major (top-to-bottom, then next column) in
    // the given order. The order is taken as-is (default sort or the user's arrangement).
    std::map<int, rect> generate_layout(const rect& r,
        int top_bar_height, size_t factor,
        const std::vector<stream_model*>& streams_ordered,
        std::map<stream_model*, int>& stream_index
    )
    {
        std::map<int, rect> results;
        if (factor == 0) return results;

        // Calc the number of rows
        auto complement = ceil((float)streams_ordered.size() / factor);

        auto cell_width = static_cast<float>(r.w / factor);
        auto cell_height = static_cast<float>(r.h / complement);

        auto it = streams_ordered.begin();
        for (auto x = 0; x < factor; x++)
        {
            for (auto y = 0; y < complement; y++)
            {
                // There might be spare boxes at the end (3 streams in 2x2 array for example)
                if (it == streams_ordered.end()) break;

                rect rxy = { r.x + x * cell_width, r.y + y * cell_height + top_bar_height,
                    cell_width, cell_height - top_bar_height };
                // Generate box to display the stream in
                results[stream_index[*it]] = rxy.adjust_ratio((*it)->size);
                ++it;
            }
        }

        return results;
    }

    // Return the total display area of the layout
    // The bigger it is, the more details we can see
    float evaluate_layout(const std::map<int, rect>& l)
    {
        float res = 0.f;
        for (auto&& kvp : l) res += kvp.second.area();
        return res;
    }

    void force_minimum_size_for_display(rs2::stream_model& model)
    {
        // patch for safety sensor
        if (model.profile.stream_type() == RS2_STREAM_SAFETY || 
            model.profile.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
        {
            // The following values have been chosen so that the safety stream's
            // metadata could be shown entirely (without that,, the safety window
            // is too thin to permit the user to see the metadata fields
            model.size.x = 7.f;
            model.size.y = 10.f;
        }
    }

    // Order the active streams for display. The default order is by stream type then index
    // (depth, color, ir1, ir2, motion...). On top of that, each camera's tiles are placed
    // according to the arrangement the user saved for that camera's serial (loaded from the
    // config file); cameras with no saved arrangement keep the default order. Live drag
    // re-arrangements are kept in the runtime _streams_order between frames.
    std::vector<stream_model*> viewer_model::order_active_streams(
        const std::set<stream_model*>& active_streams,
        const std::map<stream_model*, int>& stream_index)
    {
        std::map<int, stream_model*> by_key;
        for (auto&& sm : active_streams)
            by_key[stream_index.at(sm)] = sm;

        // Default order: by stream type, then stream index
        std::vector<stream_model*> default_ordered(active_streams.begin(), active_streams.end());
        std::sort(default_ordered.begin(), default_ordered.end(),
            [](const stream_model* sm1, const stream_model* sm2)
            {
                return (sm1->profile.stream_type() < sm2->profile.stream_type()) ||
                    ((sm1->profile.stream_type() == sm2->profile.stream_type()) && (sm1->profile.stream_index() < sm2->profile.stream_index()));
            });

        // Drop streams that are no longer active from the runtime order
        _streams_order.erase(
            std::remove_if(_streams_order.begin(), _streams_order.end(),
                [&](int key) { return by_key.find(key) == by_key.end(); }),
            _streams_order.end());

        // Append newly-activated streams, keeping their default relative order
        for (auto&& sm : default_ordered)
        {
            auto key = stream_index.at(sm);
            if (std::find(_streams_order.begin(), _streams_order.end(), key) == _streams_order.end())
                _streams_order.push_back(key);
        }

        // Apply each camera's saved arrangement: reorder a camera's streams among the slots
        // they already occupy, following the saved descriptor order. Streams not present in
        // the saved order (e.g. newly enabled) keep their relative position at the end.
        std::map<std::string, std::vector<size_t>> serial_positions;
        for (size_t i = 0; i < _streams_order.size(); i++)
        {
            auto kit = by_key.find(_streams_order[i]);
            if (kit == by_key.end()) continue;
            serial_positions[stream_serial(kit->second)].push_back(i);
        }

        for (auto&& sp : serial_positions)
        {
            const std::string& serial = sp.first;
            if (serial.empty()) continue;

            auto saved = get_saved_arrangement(serial);
            if (saved.empty()) continue;

            auto& positions = sp.second;
            std::vector<int> remaining;
            for (auto pos : positions) remaining.push_back(_streams_order[pos]);

            std::vector<int> reordered;
            for (auto&& desc : saved)
            {
                for (auto it = remaining.begin(); it != remaining.end(); ++it)
                {
                    auto kit = by_key.find(*it);
                    if (kit != by_key.end() && stream_descriptor(kit->second) == desc)
                    {
                        reordered.push_back(*it);
                        remaining.erase(it);
                        break;
                    }
                }
            }
            for (auto key : remaining) reordered.push_back(key);

            for (size_t k = 0; k < positions.size(); k++)
                _streams_order[positions[k]] = reordered[k];
        }

        std::vector<stream_model*> ordered;
        ordered.reserve(_streams_order.size());
        for (auto key : _streams_order)
        {
            auto kit = by_key.find(key);
            if (kit != by_key.end())
                ordered.push_back(kit->second);
        }

        return ordered;
    }

    // Read a camera's saved tile arrangement from the config (cached in memory). Returns an
    // empty list when the camera has no saved arrangement.
    std::vector<std::string> viewer_model::get_saved_arrangement(const std::string& serial)
    {
        auto it = _stream_arrangement_by_serial.find(serial);
        if (it != _stream_arrangement_by_serial.end())
            return it->second;

        std::vector<std::string> order;
        std::string key = "stream_layout." + serial;
        auto& cfg = config_file::instance();
        if (cfg.contains(key.c_str()))
            order = rsutils::string::split(cfg.get(key.c_str(), ""), ',');
        _stream_arrangement_by_serial[serial] = order;
        return order;
    }

    // Save the current arrangement of every active camera to the config, keyed by serial.
    // Derived from the runtime _streams_order, so it captures the latest drag re-arrangement.
    void viewer_model::persist_stream_arrangements()
    {
        std::map<std::string, std::vector<std::string>> by_serial;
        for (auto key : _streams_order)
        {
            auto it = streams.find(key);
            if (it == streams.end()) continue;
            const stream_model* sm = &it->second;
            auto serial = stream_serial(sm);
            if (serial.empty()) continue;
            by_serial[serial].push_back(stream_descriptor(sm));
        }

        auto& cfg = config_file::instance();
        for (auto&& kv : by_serial)
        {
            _stream_arrangement_by_serial[kv.first] = kv.second;

            std::string joined;
            for (size_t i = 0; i < kv.second.size(); i++)
            {
                if (i) joined += ",";
                joined += kv.second[i];
            }
            std::string key = "stream_layout." + kv.first;
            cfg.set(key.c_str(), joined.c_str());
        }
    }

    std::map<int, rect> viewer_model::calc_layout(const rect& r)
    {
        // The reserved title-bar strip at the top of each cell (see tile_grab_rect)
        const int top_bar_height = static_cast<int>(TILE_HEADER_HEIGHT);

        std::set<stream_model*> active_streams;
        std::map<stream_model*, int> stream_index;
        for (auto&& stream : streams)
        {
            if (stream.second.is_stream_visible())
            {
                force_minimum_size_for_display(stream.second);

                active_streams.insert(&stream.second);
                stream_index[&stream.second] = stream.first;
            }
        }

        if (fullscreen)
        {
            if (active_streams.count(selected_stream) == 0) fullscreen = false;
        }

        std::map<int, rect> results;

        if (fullscreen)
        {
            results[stream_index[selected_stream]] = { r.x, r.y + top_bar_height,
                                                       r.w, r.h - top_bar_height };
        }
        else
        {
            auto streams_ordered = order_active_streams(active_streams, stream_index);

            // Go over all available fx(something) layouts
            for (size_t f = 1; f <= streams_ordered.size(); f++)
            {
                auto l = generate_layout(r, top_bar_height, f,
                    streams_ordered, stream_index);

                // Keep the "best" layout in result
                if (evaluate_layout(l) > evaluate_layout(results))
                    results = l;
            }
        }

        return get_interpolated_layout(results);
    }

    // Drag one stream tile onto another to swap their positions. The swap is recorded in
    // _streams_order and takes effect on the next calc_layout (animated by the layout
    // interpolation). Active only while allow_streams_reorder is on.
    void viewer_model::handle_streams_reorder(const std::map<int, rect>& layout, const mouse_info& mouse)
    {
        const bool down = mouse.mouse_down[0];
        const float2 cursor = mouse.cursor;

        // Find the tile (frame or its title bar) currently under the cursor
        int hovered = -1;
        for (auto&& kvp : layout)
        {
            if (tile_grab_rect(kvp.second).contains(cursor))
            {
                hovered = kvp.first;
                break;
            }
        }

        if (down && !_prev_reorder_mouse_down)
        {
            // Mouse pressed - start a potential drag from the hovered tile
            _dragged_stream = hovered;
            _drag_origin = cursor;
            _is_dragging_stream = false;
        }
        else if (down && _dragged_stream != -1)
        {
            // Held - promote to an actual drag once moved past a small threshold
            if ((cursor - _drag_origin).length() > 6.f)
                _is_dragging_stream = true;
        }
        else if (!down && _prev_reorder_mouse_down)
        {
            // Released - perform the swap if dropped over a different tile
            if (_is_dragging_stream && _dragged_stream != -1 && hovered != -1 && hovered != _dragged_stream)
            {
                auto it_a = std::find(_streams_order.begin(), _streams_order.end(), _dragged_stream);
                auto it_b = std::find(_streams_order.begin(), _streams_order.end(), hovered);
                if (it_a != _streams_order.end() && it_b != _streams_order.end())
                {
                    std::iter_swap(it_a, it_b);
                    // Remember this camera's new tile arrangement (per serial) in the config
                    persist_stream_arrangements();
                }
            }
            _dragged_stream = -1;
            _is_dragging_stream = false;
        }

        _prev_reorder_mouse_down = down;
    }

    rs2::frame viewer_model::handle_ready_frames(const rect& viewer_rect, ux_window& window, int devices, std::string& error_message)
    {
        std::shared_ptr<texture_buffer> texture_frame = nullptr;
        points p;
        labeled_points lab_points;
        frame f{};
        gc_streams();

        std::map<int, frame> last_frames;
        try
        {
            // Keep frames of shown streams, their post-processed outputs, and the point cloud
            for( auto && kv : ppf.take_latest_frames( f ) )
            {
                // Keyed by uid here; re-key per tile, and where a stream is not split keep its newest class
                auto & frame = kv.second;
                auto profile_id = frame.get_profile().unique_id();
                auto stream_origin_iter = streams_origin.find( profile_id );
                if( frame.is< points >() || streams.find( profile_id ) != streams.end()
                    || ( stream_origin_iter != streams_origin.end()
                         && streams.find( stream_origin_iter->second ) != streams.end() ) )
                {
                    auto & slot = last_frames[last_frames_key( frame )];
                    if( ! slot || frame.get_frame_number() > slot.get_frame_number() )
                        slot = frame;
                }
            }

            for(auto&& f : last_frames)
                not_model->output.update_dashboards(f.second);

            // Process any object detection frames and update detected_objects overlays
            if( !paused )
                process_object_detection_frames( last_frames );

            for( auto && frame : last_frames )
            {
                auto f = frame.second;

                const bool device_pc = ( f.is< points >() || f.is< colored_points >() )
                                    && f.get_profile().stream_type() == RS2_STREAM_POINT_CLOUD;
                if (device_pc)
                {
                    // Device point cloud: drawn on its own in 3D; still uploaded below for its 2D tile
                    if (!paused)
                    {
                        // A point cloud has no 2D picture of its own: go to 3D when the stream starts (once, so
                        // switching back to 2D while it streams is respected)
                        const bool starting = !last_device_points;
                        update_device_points(f);
                        if (starting)
                            switch_to_3d_view(window, viewer_rect);
                    }
                }
                else if (f.is< points >())  // find and store the 3d points frame for later use
                {
                    if (!paused)
                        p = f.as< points >();
                    continue;
                }

                // Occupancy grid is an image: go to 2D when it starts (once)
                if (!paused && f.get_profile().stream_type() == RS2_STREAM_OCCUPANCY && !_occupancy_active)
                {
                    _occupancy_active = true;
                    switch_to_2d_view();
                }

                if (f.is<labeled_points>())
                {
                    if (!paused)
                    {
                        lab_points = f.as<labeled_points>();
                        // Labeled point cloud is a 3D stream too: go to 3D when it starts (once)
                        if (!_lpcl_active)
                        {
                            _lpcl_active = true;
                            switch_to_3d_view(window, viewer_rect);
                        }
                    }
                }

                auto texture = upload_frame( std::move( f ) );

                // 2D tile of the device cloud: the colorized depth image, as the host depth tile, not raw x,y,z
                if (device_pc && texture && _device_pc_colors)
                    texture->upload(_device_pc_colors);

                // A split stream's passive frames carry the offset key; the point cloud texture follows the active class
                if ( frame.first == f.get_profile().unique_id() && should_texture_frame_be_updated(f) )
                {
                    texture_frame = texture;
                }
            }
        }
        catch (const error& ex)
        {
            error_message = error_to_string(ex);
        }
        catch (const std::exception& ex)
        {
            error_message = ex.what();
        }

        window.begin_viewport();

        auto flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus
            | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 5, 5 });
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);

        ImGui::SetNextWindowPos({ viewer_rect.x, viewer_rect.y });
        ImGui::SetNextWindowSize({ viewer_rect.w, viewer_rect.h });
        ImGui::SetNextWindowBgAlpha(0.f);
        ImGui::Begin("Viewport", nullptr,flags);

        try
        {
            draw_viewport( viewer_rect, window, devices, error_message, 
                texture_frame, p, lab_points );

            modal_notification_on = not_model->draw( window,
                                                     static_cast< int >( window.width() ),
                                                     static_cast< int >( window.height() ),
                                                     error_message );
        }
        catch( const error & e )
        {
            error_message = error_to_string( e );
        }
        catch( const std::exception & e )
        {
            error_message = e.what();
        }

        popup_if_error(window, error_message);

        if (!_active_popups.empty())
            show_popup(window, _active_popups.front());

        ImGui::End();
        ImGui::PopStyleVar(2);

        error_message = "";

        return f;
    }

    void viewer_model::reset_camera(float3 p)
    {
        target = { 0.0f, 0.0f, 0.0f };
        pos = p;

        // initialize "up" to be tangent to the sphere!
        // up = cross(cross(look, world_up), look)
        {
            float3 look = { target.x - pos.x, target.y - pos.y, target.z - pos.z };
            look = look.normalized();

            float world_up[3] = { 0.0f, 1.0f, 0.0f };

            float across[3] = {
                look.y * world_up[2] - look.z * world_up[1],
                look.z * world_up[0] - look.x * world_up[2],
                look.x * world_up[1] - look.y * world_up[0],
            };

            up.x = across[1] * look.z - across[2] * look.y;
            up.y = across[2] * look.x - across[0] * look.z;
            up.z = across[0] * look.y - across[1] * look.x;

            float up_len = up.length();
            up.x /= -up_len;
            up.y /= -up_len;
            up.z /= -up_len;
        }
    }

    namespace {
        // Two ladders, deliberately different scopes:
        //
        // k_snap_ladder — used by nice_step_for_range for the *bounds smoothing*
        // snap grid. Its finest entry is 0.05 m; a finer snap grid would make
        // the deadband very tight (½·step) and let sub-cm smoothed jitter cross
        // it, defeating the hysteresis. So the snap grid stays coarse.
        //
        // k_label_ladder — used by the *tick-label picker* in draw_color_ruler.
        // Extended with sub-cm steps so a narrow ruler (~1 cm) still gets 3-6
        // labeled ticks instead of a single "5.00" floating alone. The label
        // grid can safely be finer than the snap grid — labels are cosmetic and
        // change only when the snapped bounds themselves cross a snap-step.
        static constexpr float k_snap_ladder[] = {
            0.05f, 0.10f, 0.25f, 0.5f, 1.f, 2.f, 5.f, 10.f, 20.f, 50.f, 100.f
        };
        static constexpr float k_label_ladder[] = {
            0.001f, 0.002f, 0.005f, 0.01f, 0.02f,
            0.05f, 0.10f, 0.25f, 0.5f, 1.f, 2.f, 5.f, 10.f, 20.f, 50.f, 100.f
        };

        // Snap grid: coarsest step that keeps ~≤10 grid cells across the range.
        // Verified to match the previous hardcoded thresholds through 20 m; beyond
        // that, extrapolates sensibly (100 m → 10 m step instead of the old 5 m).
        float nice_step_for_range(float range)
        {
            for (float s : k_snap_ladder)
            {
                if (range <= s * 10.f) return s;
            }
            return k_snap_ladder[sizeof(k_snap_ladder)/sizeof(k_snap_ladder[0]) - 1];
        }

        // p in [0,1]. Modifies the vector via nth_element — cheap and avoids a full sort.
        float percentile(std::vector<float>& v, float p)
        {
            if (v.empty()) return 0.f;
            if (p < 0.f) p = 0.f;
            if (p > 1.f) p = 1.f;
            size_t idx = static_cast<size_t>(p * (v.size() - 1));
            std::nth_element(v.begin(), v.begin() + idx, v.end());
            return v[idx];
        }
    }

    void viewer_model::draw_color_ruler(const mouse_info& mouse,
                                        const stream_model& s_model,
                                        const rect& stream_rect,
                                        std::vector<rgb_per_distance> rgb_per_distance_vec,
                                        const ruler_bounds& bounds,
                                        const std::string& ruler_units)
    {
        const float ruler_min = bounds.min;
        const float ruler_max = bounds.max;
        const float ruler_range = ruler_max - ruler_min;
        if (rgb_per_distance_vec.empty() || (ruler_range <= 0.f))
            return;

        std::sort(rgb_per_distance_vec.begin(), rgb_per_distance_vec.end(), [](const rgb_per_distance& a,
            const rgb_per_distance& b) {
            return a.depth_val < b.depth_val;
        });

        const auto stream_height = stream_rect.y + stream_rect.h;
        const auto stream_width = stream_rect.x + stream_rect.w;

        static const auto ruler_distance_offset = 10;
        auto bottom_y_ruler = stream_height - ruler_distance_offset;
        if (s_model.texture->zoom_preview)
        {
            bottom_y_ruler = s_model.texture->curr_preview_rect.y - ruler_distance_offset;
        }

        static const auto top_y_offset = 50;
        auto top_y_ruler = stream_rect.y + top_y_offset;
        if (s_model.show_stream_details)
        {
            top_y_ruler = s_model.curr_info_rect.y + s_model.curr_info_rect.h + ruler_distance_offset;
        }

        static const auto left_x_colored_ruler_offset = 55;
        static const auto colored_ruler_width = 20;
        const auto left_x_colored_ruler = stream_width - left_x_colored_ruler_offset;
        const auto right_x_colored_ruler = stream_width - (left_x_colored_ruler_offset - colored_ruler_width);
        assert((bottom_y_ruler - top_y_ruler) != 0.f);
        // px per meter for depth->y mapping (independent of ruler start offset).
        const auto ratio = (bottom_y_ruler - top_y_ruler) / ruler_range;

        static const auto numbered_ruler_width = 20.f;
        const auto right_x_numbered_ruler = right_x_colored_ruler + numbered_ruler_width;
        static const auto hovered_numbered_ruler_opac = 0.8f;
        static const auto unhovered_numbered_ruler_opac = 0.6f;
        float colored_ruler_opac = unhovered_numbered_ruler_opac;
        float numbered_ruler_background_opac = unhovered_numbered_ruler_opac;
        bool is_ruler_hovered = false;
        if (mouse.cursor.x >= left_x_colored_ruler &&
            mouse.cursor.x <= right_x_numbered_ruler &&
            mouse.cursor.y >= top_y_ruler &&
            mouse.cursor.y <= bottom_y_ruler)
            is_ruler_hovered = true;

        if (is_ruler_hovered)
        {
            std::stringstream ss;
            auto relative_mouse_y = ImGui::GetMousePos().y - top_y_ruler;
            auto y = (bottom_y_ruler - top_y_ruler) - relative_mouse_y;
            ss << std::fixed << std::setprecision(2) << (ruler_min + y / ratio) << ruler_units;
            RsImGui::CustomTooltip("%s", ss.str().c_str());
            colored_ruler_opac = 1.f;
            numbered_ruler_background_opac = hovered_numbered_ruler_opac;
        }

        // Draw a background to the numbered ruler
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.0, 0.0, 0.0, numbered_ruler_background_opac);
        glBegin(GL_POLYGON);
        glVertex2f(right_x_colored_ruler, top_y_ruler);
        glVertex2f(right_x_numbered_ruler , top_y_ruler);
        glVertex2f(right_x_numbered_ruler , bottom_y_ruler);
        glVertex2f(right_x_colored_ruler, bottom_y_ruler);
        glEnd();

        // Numbered ruler. Labels sit only on nice-step multiples that fall inside
        // the bar — no forced min/max, no rounded-off duplicate at either end.
        // Aim for 3-6 labels; walk the ladder fine→coarse and take the smallest
        // step whose tick count is ≤ 6. If that step happens to give < 3 labels
        // (only possible when the range is under the finest ladder entry), fall
        // back one entry (finer) so a narrow ruler still gets ~7-11 sub-cm
        // labels rather than a single lonely one.
        const float x_ruler_val = right_x_colored_ruler + 4.0f;
        const auto  font_size   = ImGui::GetFontSize();
        const int   n_ladder    = static_cast<int>(sizeof(k_label_ladder)/sizeof(k_label_ladder[0]));

        auto tick_count = [ruler_min, ruler_max](float s) {
            const float first = std::ceil(ruler_min / s - 1e-4f) * s;
            if (first > ruler_max + 1e-4f) return 0;
            return static_cast<int>(std::floor((ruler_max + 1e-4f - first) / s)) + 1;
        };

        float draw_step = k_label_ladder[0];
        for (int i = 0; i < n_ladder; ++i)
        {
            const int n = tick_count(k_label_ladder[i]);
            if (n > 6) continue;
            draw_step = (n >= 3 || i == 0) ? k_label_ladder[i] : k_label_ladder[i - 1];
            break;
        }

        // Decimals: fewest that still distinguish adjacent step multiples.
        // ≥1 m → 0; ≥0.1 → 1; ≥0.01 → 2; smaller (0.001/0.002/0.005) → 3.
        const int decimals = (draw_step >= 1.f   - 1e-5f) ? 0
                           : (draw_step >= 0.1f  - 1e-5f) ? 1
                           : (draw_step >= 0.01f - 1e-6f) ? 2
                                                         : 3;
        auto fmt_label = [decimals](float v) {
            std::stringstream ss;
            ss << std::fixed << std::setprecision(decimals) << v;
            return ss.str();
        };

        // Overlap guard: skip a tick if its glyph would collide with the last
        // placed one. Loop runs small v → large v, i.e. bottom → top in screen
        // space, so `last_ly` (previous, larger y) is always below the next.
        const float first_tick   = std::ceil(ruler_min / draw_step - 1e-4f) * draw_step;
        const float min_vertical = font_size + 2.f;
        float       last_ly      = 1e30f;   // sentinel; first tick always passes the gap check
        for (float v = first_tick; v <= ruler_max + 1e-4f; v += draw_step)
        {
            const float y = bottom_y_ruler - (v - ruler_min) * ratio;
            if (y < top_y_ruler || y > bottom_y_ruler) continue;
            // Keep the label glyph inside the bar even for ticks flush at either edge.
            float ly = y - font_size / 2.f;
            if (ly < top_y_ruler)                ly = top_y_ruler;
            if (ly > bottom_y_ruler - font_size) ly = bottom_y_ruler - font_size;
            if (last_ly - ly < min_vertical) continue;
            ImGui::SetCursorScreenPos({ x_ruler_val, ly });
            ImGui::TextUnformatted(fmt_label(v).c_str());
            last_ly = ly;
        }

        auto total_depth_scale = rgb_per_distance_vec.back().depth_val - rgb_per_distance_vec.front().depth_val;
        static const auto sensitivity_factor = 0.01f;
        auto sensitivity = sensitivity_factor * total_depth_scale;

        // Draw colored ruler
        auto last_y = bottom_y_ruler;
        auto last_depth_value = 0.f;
        size_t last_index = 0;
        for (size_t i = 1; i < rgb_per_distance_vec.size(); ++i)
        {
            auto curr_depth = rgb_per_distance_vec[i].depth_val;
            if ((((curr_depth - last_depth_value) < sensitivity) && (i != rgb_per_distance_vec.size() - 1)))
                continue;

            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            glBegin(GL_QUADS);
            glColor4f(rgb_per_distance_vec[last_index].rgb_val.r / 255.f,
                      rgb_per_distance_vec[last_index].rgb_val.g / 255.f,
                      rgb_per_distance_vec[last_index].rgb_val.b / 255.f,
                      colored_ruler_opac);
            glVertex2f(left_x_colored_ruler, last_y);
            glVertex2f(right_x_colored_ruler, last_y);

            last_depth_value = curr_depth;
            last_index = i;

            // Map depth into the [top_y_ruler, bottom_y_ruler] strip, clipping any
            // pixels that fall outside the current [ruler_min, ruler_max] window.
            float y = bottom_y_ruler - (curr_depth - ruler_min) * ratio;
            if (y < top_y_ruler)    y = top_y_ruler;
            if (y > bottom_y_ruler) y = bottom_y_ruler;
            if (i == (rgb_per_distance_vec.size() - 1)) y = top_y_ruler;

            glColor4f(rgb_per_distance_vec[i].rgb_val.r / 255.f,
                      rgb_per_distance_vec[i].rgb_val.g / 255.f,
                      rgb_per_distance_vec[i].rgb_val.b / 255.f,
                      colored_ruler_opac);

            glVertex2f(right_x_colored_ruler, y);
            glVertex2f(left_x_colored_ruler, y);
            last_y = y;
            glEnd();
        }

        // Draw ruler border
        static const auto top_line_offset = 0.5f;
        static const auto right_line_offset = top_line_offset / 2;
        glColor4f(0.0, 0.0, 0.0, colored_ruler_opac);
        glBegin(GL_LINE_LOOP);
        glVertex2f(left_x_colored_ruler - top_line_offset, top_y_ruler - top_line_offset);
        glVertex2f(right_x_numbered_ruler + right_line_offset / 2, top_y_ruler - top_line_offset);
        glVertex2f(right_x_numbered_ruler + right_line_offset / 2, bottom_y_ruler + top_line_offset);
        glVertex2f(left_x_colored_ruler - top_line_offset, bottom_y_ruler + top_line_offset);
        glEnd();
    }

    void viewer_model::sample_ruler_pixels( const rs2::video_frame & depth, const rs2::video_frame & colorized,
                                            std::vector< rgb_per_distance > & colors, std::vector< float > & distances )
    {
        auto width = depth.get_width();
        auto height = depth.get_height();
        // The colorized pixels are indexed by depth position, so the two must be the same size
        if( RS2_FORMAT_RGB8 != colorized.get_profile().format()
            || colorized.get_width() != width || colorized.get_height() != height )
            return;
        auto depth_data = static_cast< const uint16_t * >( depth.get_data() );
        auto colorized_data = static_cast< const uint8_t * >( colorized.get_data() );
        // Take the scale off the frame, like the colorizer does: sensors that don't
        // expose RS2_OPTION_DEPTH_UNITS (DDS) leave the cached value at its 1.0 default.
        const float depth_scale = depth.as< depth_frame >().get_units();
        static const auto skip_pixels_factor = 30;
        for( uint64_t i = 0; i < height; i += skip_pixels_factor )
        {
            for( uint64_t j = 0; j < width; j += skip_pixels_factor )
            {
                auto depth_index = i * width + j;
                auto length = depth_data[depth_index] * depth_scale;
                if( length > 0.f )
                {
                    auto colorized_index = depth_index * 3;
                    colors.push_back( { length,
                                        { colorized_data[colorized_index],
                                          colorized_data[colorized_index + 1],
                                          colorized_data[colorized_index + 2] } } );
                    distances.push_back( length );
                }
            }
        }
    }

    // Mirrors the tile colorizer's settings, so the ruler colors match what the tile shows.
    static void copy_colorizer_options( rs2::colorizer & from, rs2::colorizer & to )
    {
        // The preset rewrites the other options, so it goes first and the explicit values land on top of it.
        // Setting min/max distance turns histogram equalization off, so that one goes last.
        auto options = from.get_supported_options();
        auto rank = []( rs2_option o )
        {
            return o == RS2_OPTION_VISUAL_PRESET ? 0 : o == RS2_OPTION_HISTOGRAM_EQUALIZATION_ENABLED ? 2 : 1;
        };
        std::stable_sort( options.begin(), options.end(),
                          [&]( rs2_option a, rs2_option b ) { return rank( a ) < rank( b ); } );
        for( auto option : options )
        {
            if( from.is_option_read_only( option ) || ! to.supports( option ) || to.is_option_read_only( option ) )
                continue;
            auto value = from.get_option( option );
            if( to.get_option( option ) != value )
                to.set_option( option, value );
        }
    }

    bool viewer_model::sample_ruler( int stream_key, stream_model & s_model,
                                     std::vector< rgb_per_distance > & colors, std::vector< float > & distances )
    {
        auto depth = s_model.texture->get_last_frame().as< video_frame >();
        auto colorized = s_model.texture->get_last_frame( true ).as< video_frame >();
        if( ! depth || ! colorized )
            return false;

        // CPU-colorized tile: its pixels are already in memory, so sampling every frame costs next to nothing.
        if( ! colorized.is< gl::gpu_frame >() )
        {
            sample_ruler_pixels( depth, colorized, colors, distances );
            return ! distances.empty();
        }

        // GPU-colorized tile: reading its pixels waits on the GPU while holding the GL context the post-processing thread
        // uploads through, stalling both under load. The depth pixels are kept on the CPU, so colorize those there instead.
        // That is an extra colorization, redo only for a new frame and at most every 100 ms, refreshes fast enough for a scale.
        auto & cached = _gpu_ruler_samples[stream_key];
        auto now = std::chrono::steady_clock::now();
        if( depth.get_frame_number() != cached.frame_number && now - cached.taken > std::chrono::milliseconds( 100 ) )
        {
            if( ! _ruler_colorizer )
                _ruler_colorizer = std::make_shared< rs2::colorizer >();
            copy_colorizer_options( *s_model.texture->colorize, *_ruler_colorizer );
            cached.colors.clear();
            cached.distances.clear();
            sample_ruler_pixels( depth, _ruler_colorizer->colorize( depth ), cached.colors, cached.distances );
            cached.frame_number = depth.get_frame_number();
            cached.taken = now;
        }
        colors = cached.colors;
        distances = cached.distances;
        return ! distances.empty();
    }

    viewer_model::ruler_bounds viewer_model::calculate_ruler_bounds(
        std::vector<float> distances, stream_model& s_model)
    {
        assert(!distances.empty());

        // 1) User override short-circuits the data-driven path.
        if (s_model.ruler_mode == ruler_range_mode::fixed_user)
        {
            float lo = std::max(0.f, s_model.ruler_fixed_min);
            float hi = std::max(lo + k_min_ruler_gap, s_model.ruler_fixed_max);
            s_model.ruler_state.snapped_min = lo;
            s_model.ruler_state.snapped_max = hi;
            s_model.ruler_state.smoothed_min = lo;
            s_model.ruler_state.smoothed_max = hi;
            s_model.ruler_state.initialized = true;
            return { lo, hi };
        }

        // 2) Auto: percentile-driven raw bounds with symmetric 5% headroom on
        //    each side. Cache the span before mutating either endpoint — else
        //    the second line's headroom would ride the already-shrunk raw_lo.
        float raw_lo = percentile(distances, 0.05f);
        float raw_hi = percentile(distances, 0.95f);
        const float span = std::max(raw_hi - raw_lo, 0.05f);
        raw_lo = std::max(0.f, raw_lo - 0.05f * span);
        raw_hi = raw_hi + 0.05f * span;
        if (raw_hi <= raw_lo) raw_hi = raw_lo + 0.05f;

        // 3) Asymmetric EMA hysteresis. "Expand" (max moves up, min moves down)
        //    tracks fast so the ruler grows immediately when a farther object
        //    appears; "contract" tracks slowly so a brief close-up doesn't
        //    collapse the ruler. Attack/release, the same trick a compressor uses.
        auto& st = s_model.ruler_state;
        constexpr float alpha_fast = 0.25f;   // ~4-frame attack
        constexpr float alpha_slow = 0.03f;   // ~30-frame release (~1 s @ 30 fps)

        auto ema = [](float& state, float target, float alpha_expand, float alpha_contract, bool max_edge)
        {
            const bool expanding = max_edge ? (target > state) : (target < state);
            const float a = expanding ? alpha_expand : alpha_contract;
            state = (1.f - a) * state + a * target;
        };

        if (!st.initialized)
        {
            st.smoothed_min = raw_lo;
            st.smoothed_max = raw_hi;
            float step0 = nice_step_for_range(std::max(0.05f, st.smoothed_max - st.smoothed_min));
            st.snapped_min = std::max(0.f, std::floor(st.smoothed_min / step0) * step0);
            st.snapped_max = std::ceil(st.smoothed_max / step0) * step0;
            if (st.snapped_max <= st.snapped_min) st.snapped_max = st.snapped_min + step0;
            st.initialized = true;
            return { st.snapped_min, st.snapped_max };
        }
        ema(st.smoothed_max, raw_hi, alpha_fast, alpha_slow, /*max_edge=*/true);
        ema(st.smoothed_min, raw_lo, alpha_fast, alpha_slow, /*max_edge=*/false);

        // 4) Asymmetric deadband: expand at ½·step (snap up quickly when needed),
        //    contract only at 1½·step (three times harder to shrink than grow),
        //    so a bound sitting near a tick edge doesn't ping-pong.
        const float cur_range = std::max(0.05f, st.snapped_max - st.snapped_min);
        const float cur_step  = nice_step_for_range(cur_range);

        auto needs_resnap = [cur_step](float snapped, float smoothed, bool max_edge)
        {
            const float diff = smoothed - snapped;
            const bool expanding = max_edge ? (diff > 0.f) : (diff < 0.f);
            const float threshold = expanding ? 0.5f * cur_step : 1.5f * cur_step;
            return std::fabs(diff) > threshold;
        };
        const bool re_snap = needs_resnap(st.snapped_max, st.smoothed_max, true)
                          || needs_resnap(st.snapped_min, st.smoothed_min, false);

        if (re_snap)
        {
            const float new_range = std::max(0.05f, st.smoothed_max - st.smoothed_min);
            const float step      = nice_step_for_range(new_range);
            st.snapped_min = std::max(0.f, std::floor(st.smoothed_min / step) * step);
            st.snapped_max = std::ceil(st.smoothed_max / step) * step;
            if (st.snapped_max <= st.snapped_min) st.snapped_max = st.snapped_min + step;
        }
        return { st.snapped_min, st.snapped_max };
    }

    void viewer_model::render_2d_view(const rect& view_rect,
        ux_window& win, int output_height,
        ImFont *font1, ImFont *font2, size_t dev_model_num,
        const mouse_info &mouse, std::string& error_message)
    {
        static rsutils::time::periodic_timer every_sec(std::chrono::seconds(1));
        static bool icon_visible = false;
        if (every_sec) icon_visible = !icon_visible;
        float alpha = icon_visible ? 1.f : 0.2f;

        glViewport(0, 0,
            static_cast<GLsizei>(win.framebuf_width()), static_cast<GLsizei>(win.framebuf_height()));
        glLoadIdentity();
        glOrtho(0, win.width(), win.height(), 0, -1, +1);

        auto layout = calc_layout(view_rect);

        if ((layout.size() == 0) && (dev_model_num > 0))
        {
            show_no_stream_overlay(font2, static_cast<int>(view_rect.x), static_cast<int>(view_rect.y), static_cast<int>(win.width()), static_cast<int>(win.height() - output_height));
        }

        // While in re-arrange mode we drive tile drag-to-swap and suppress the per-tile
        // mouse interactions (zoom/pan/ruler) by feeding the tiles a neutral mouse.
        const bool reorder_mode = allow_streams_reorder && !fullscreen && layout.size() > 1;
        mouse_info neutral_mouse{};
        neutral_mouse.cursor = neutral_mouse.prev_cursor = { -1e5f, -1e5f };
        if (reorder_mode)
        {
            handle_streams_reorder(layout, mouse);
        }
        else
        {
            // Clear any drag state so a drag interrupted by leaving re-arrange mode (toggle
            // off, fullscreen, last stream closed) can't trigger a phantom swap on re-entry.
            _dragged_stream = -1;
            _is_dragging_stream = false;
            _prev_reorder_mouse_down = false;
        }
        const mouse_info& active_mouse = reorder_mode ? neutral_mouse : mouse;

        for (auto &&kvp : layout)
        {
            auto&& view_rect = kvp.second;
            auto stream = kvp.first;
            auto&& stream_mv = streams[stream];
            auto stream_size = stream_mv.size;
            // MAP1 frames are transposed for display, so fit the tile to the actual texture size,
            // not stream_mv.size (which stays native - it also drives "Display Size" UI text).
            auto occ_geom = stream_mv.texture->last_occupancy_geometry;
            if (stream_mv.profile.stream_type() == RS2_STREAM_OCCUPANCY && occ_geom.valid)
                stream_size = { static_cast<float>(occ_geom.tex_cols), static_cast<float>(occ_geom.tex_rows) };
            auto stream_rect = view_rect.adjust_ratio(stream_size).grow(-3);

            if (should_render_frame(stream_mv)) {
                stream_mv.show_frame(stream_rect, active_mouse, error_message);
            }

            // The RGB mask lines up with the color stream object detection runs on: blend it over that tile
            if (stream_mv.profile.stream_type() == RS2_STREAM_COLOR && stream_mv.dev
                && stream_mv.profile.stream_index() == od_color_stream_index(stream_mv.dev->dev_model))
                for (auto&& s : streams)
                    if (s.second.profile.stream_type() == RS2_STREAM_SEGMENTATION && s.second.overlay_on_color
                        && s.second.dev && s.second.dev->streaming && s.second.dev->dev_model == stream_mv.dev->dev_model
                        && s.second.texture->get_last_frame())
                        s.second.texture->show_over(stream_rect, 0.5f, stream_mv._normalized_zoom);

            auto p = stream_mv.dev->dev.as<playback>();
            float posX = stream_rect.x + 9;
            float posY = stream_rect.y - 26;

            if (!stream_mv.is_stream_alive())
            {
                std::string message = rsutils::string::from() << textual_icons::exclamation_triangle << " No Frames Received!";
                show_icon(font2, "warning_icon", message.c_str(),
                    static_cast<int>(stream_rect.center().x - 100),
                    static_cast<int>(stream_rect.center().y - 25),
                    stream_mv.ui_key,
                    blend(dark_red, alpha),
                    "Did not receive frames from the platform within a reasonable time window,\nplease try reducing the FPS or the resolution");
            }

            stream_mv.show_stream_header(font1, stream_rect, *this);
            stream_mv.show_stream_footer(font1, stream_rect, active_mouse, streams, *this);


            // H264 is passthrough for applications that decode it themselves. Decoding it here cannot work: the render
            // loop only ever sees the newest frame, while an H.264 decoder needs every access unit, in order.
            if (val_in_range(stream_mv.profile.format(), { RS2_FORMAT_RAW10, RS2_FORMAT_H264 }))
            {
                show_rendering_not_supported(font2, static_cast<int>(stream_rect.x), static_cast<int>(stream_rect.y), static_cast<int>(stream_rect.w),
                    static_cast<int>(stream_rect.h), stream_mv.profile.format());
            }

            if (stream_mv.dev->_is_being_recorded)
            {
                show_recording_icon(font2, static_cast<int>(posX), static_cast<int>(posY), stream_mv.ui_key, alpha);
                posX += 23;
            }
            if (stream_mv.dev->is_paused() || (p && p.current_status() == RS2_PLAYBACK_STATUS_PAUSED))
                show_paused_icon(font2, static_cast<int>(posX), static_cast<int>(posY), stream_mv.ui_key);

            auto stream_type = stream_mv.profile.stream_type();

            if (streams[stream].is_stream_visible())
                switch (stream_type)
            {
                {
                    case RS2_STREAM_GYRO: /* Fall Through */
                    case RS2_STREAM_ACCEL:
                        if( rs2::frame frame = streams[stream].texture->get_last_frame() )
                        {
                            auto motion = frame.as< motion_frame >();
                            if( motion.get() )
                            {
                                auto axis = motion.get_motion_data();
                                stream_mv.show_stream_imu( font1,
                                                           stream_rect,
                                                           axis,
                                                           active_mouse,
                                                           stream_type == RS2_STREAM_GYRO ? "Radians/Sec" : "Meter/Sec^2" );
                            }
                        }
                        break;

                    case RS2_STREAM_MOTION:
                        if( rs2::frame frame = streams[stream].texture->get_last_frame() )
                        {
                            auto & motion = *reinterpret_cast< const rs2_combined_motion * >( frame.get_data() );
                            auto height = stream_mv.show_stream_imu( font1,
                                                                     stream_rect,
                                                                     { (float)motion.linear_acceleration.x,
                                                                       (float)motion.linear_acceleration.y,
                                                                       (float)motion.linear_acceleration.z },
                                                                     active_mouse,
                                                                     "Meter/Sec^2",
                                                                     "Linear Acceletion" );
                            stream_mv.show_stream_imu( font1,
                                                       stream_rect,
                                                       { (float)motion.angular_velocity.x,
                                                         (float)motion.angular_velocity.y,
                                                         (float)motion.angular_velocity.z },
                                                       active_mouse,
                                                       "Radians/Sec",
                                                       "Angular Velocity",
                                                       height + 9 );
                        }
                        break;

                    case RS2_STREAM_POSE:
                    {
                        auto pose = streams[stream].texture->get_last_frame().as<pose_frame>();
                        if (pose.get() && !stream_mv.show_metadata)
                        {
                            auto pose_data = pose.get_pose_data();
                            auto const values_h = stream_mv.show_pose_values({ stream_rect.x, stream_rect.y }, pose_data);
                            if (streams[stream].show_stream_details && stream_rect.contains(win.get_mouse().cursor))
                                stream_mv.show_stream_pose(font1,
                                stream_rect, pose_data,
                                stream_type, (*this).fullscreen, values_h + 30.0f, *this);
                        }

                        break;
                    }
                    case RS2_STREAM_OCCUPANCY:
                        auto frame = streams[stream].texture->get_last_frame();
                        auto zoom = streams[stream].dev->normalized_zoom.w;
                        if (frame && frame.get_data() && streams[stream].show_safety_zones_2d && zoom == 1)
                        {
                            draw_zone_2d(Zone::Diagnostic, stream_rect, frame);
                            draw_zone_2d(Zone::Warning, stream_rect, frame);
                            draw_zone_2d(Zone::Danger, stream_rect, frame);
                        }
                        if (frame && frame.get_data() && streams[stream].show_distance_grid_2d
                            && streams[stream].dev && device_has_depth_mapping(streams[stream].dev->dev))
                        {
                            auto geom = streams[stream].texture->last_occupancy_geometry;
                            if (geom.valid && geom.cell_size_cm > 0.f)
                            {
                                draw_distance_grid_2d(stream_rect, streams[stream].distance_grid_cell_size_cm,
                                                       streams[stream].dev->normalized_zoom,
                                                       geom.tex_cols, geom.tex_rows, geom.cell_size_cm);
                            }
                        }
                        break;
                }
            }

            // Detection overlays only make sense on the color stream object detection runs on; bbox coords are in that stream's frame space.
            if( stream_mv.profile.stream_type() == RS2_STREAM_COLOR && stream_mv.dev
                && stream_mv.profile.stream_index() == od_color_stream_index( stream_mv.dev->dev_model ) )
            {
                static std::vector< std::pair< ImColor, bool > > colors =
                {
                    { ImColor( 1.f, 1.f, 1.f, 1.f ), false },  // the default color
                    { ImColor( 1.f, 0.f, 0.f, 1.f ), false },
                    { ImColor( 0.f, 1.f, 0.f, 1.f ), false },
                    { ImColor( 0.f, 0.f, 1.f, 1.f ), false },
                    { ImColor( 1.f, 0.f, 1.f, 1.f ), false },
                    { ImColor( 1.f, 1.f, 0.f, 1.f ), false },
                };
                typedef size_t ColorIdx;
                static std::map< size_t, ColorIdx > id2color;

                // Returns the color (from those pre-defined above) for the given object, based on its ID
                auto get_color = [&]( object_in_frame const & object ) -> ImColor
                {
                    ColorIdx & color = id2color[object.id];  // Creates it with 0 as default if not already there
                    if( color < int( colors.size() ))
                    {
                        if( color > 0 )
                            return colors[color].first;  // Return an already-assigned color
                        // Find the next available color
                        size_t x = 0;
                        for( auto & p : colors )
                        {
                            bool & in_use = p.second;
                            if( !in_use )
                            {
                                in_use = true;
                                color = x;
                                return p.first;
                            }
                            ++x;
                        }
                        // No available color; use the default and mark the object so we don't do this again
                        color = 100;
                    }
                    // If we're here it's because there're more objects than colors
                    return colors[0].first;
                };

                glColor3f( 1, 1, 1 );
                auto p_objects = stream_mv.dev->detected_objects;
                std::lock_guard< std::mutex > lock( p_objects->mutex );

                // Mark colors that are no longer in use
                for( auto it = id2color.begin(); it != id2color.end(); )
                {
                    size_t id = it->first;
                    bool found = false;
                    for( object_in_frame & object : *p_objects )
                    {
                        if( object.id == id )
                        {
                            found = true;
                            break;
                        }
                    }
                    if( !found )
                    {
                        colors[it->second].second = false;  // no longer in use
                        auto it_to_erase = it++;
                        id2color.erase( it_to_erase );
                    }
                    else
                    {
                        ++it;
                    }
                }


                for( object_in_frame & object : *p_objects )
                {
                    // Map through the zoom window, as the texture is drawn, and skip boxes outside it
                    rect const unbbox = object.normalized_color_bbox.normalize( stream_mv.dev->normalized_zoom )
                                            .unnormalize( stream_rect ).cut_by( stream_rect );
                    if( ! unbbox )
                        continue;
                    rect bbox = unbbox.grow( 10, 5 ).cut_by( stream_rect );  // Allow more text, and easier identification of the face

                    float a = 0.75f;
                    auto frame_color = colors[2].first; // Green by default, good contrast.
                    if( object.type == object_type::face )
                    {  // For faces, the bounding box is drawn with an opacity according to the face's distance - the
                       // farther it is, the more transparent it is, so that closer faces are more visible and easier to identify
                        float const max_depth = 2.f;
                        float const min_depth = 0.8f;
                        float const depth_range = max_depth - min_depth;
                        float usable_depth = std::min( object.mean_depth, max_depth );
                        a = 0.75f * (max_depth - usable_depth) / depth_range + 0.25f;
                        frame_color = get_color( object ); // Each face gets a unique color, so that it's easier to identify them across frames
                    }

                    // Don't draw text in boxes that are too small...
                    auto h = bbox.h;
                    ImGui::PushStyleColor( ImGuiCol_Text, ImVec4( 1.f, 1.f, 1.f, a ) );
                    ImColor bg( dark_sensor_bg.x, dark_sensor_bg.y, dark_sensor_bg.z, dark_sensor_bg.w * a );

                    if( fabs(object.mean_depth) > 0.f )
                    {
                        ImGui::PushFont( font2 );
                        std::string const depth_str = rsutils::string::from() << std::setprecision( 2 ) << object.mean_depth << " m";
                        auto const depth_size = ImGui::CalcTextSize( depth_str.c_str() );
                        if( depth_size.y < h && depth_size.x < bbox.w )
                        {
                            ImGui::GetWindowDrawList()->AddRectFilled(
                                { bbox.x + 1, bbox.y + 1 },
                                { bbox.x + depth_size.x + 20, bbox.y + depth_size.y + 6 },
                                bg );
                            ImGui::SetCursorScreenPos( { bbox.x + 10, bbox.y + 3 } );
                            ImGui::Text( "%s", depth_str.c_str() );
                            h -= depth_size.y;
                        }
                        ImGui::PopFont();
                    }
                    if( ! object.name.empty() )
                    {
                        auto size = ImGui::CalcTextSize( object.name.c_str() );
                        if( size.y < h  &&  size.x < bbox.w )
                        {
                            ImGui::GetWindowDrawList()->AddRectFilled(
                                { bbox.x + bbox.w - size.x - 20, bbox.y + bbox.h - size.y - 6 },
                                { bbox.x + bbox.w - 1, bbox.y + bbox.h - 1 },
                                bg );
                            ImGui::SetCursorScreenPos( { bbox.x + bbox.w - size.x - 10, bbox.y + bbox.h - size.y - 4 } );
                            ImGui::Text("%s",  object.name.c_str() );
                            h -= size.y;
                        }
                    }

                    ImGui::PopStyleColor();

                    // The rectangle itself is always drawn, in the same color as the text
                    glColor3f( a * frame_color.Value.x, a * frame_color.Value.y, a * frame_color.Value.z );
                    draw_rect( bbox, 2 );

                }
            }

            glColor3f(header_window_bg.x, header_window_bg.y, header_window_bg.z);
            stream_rect.y -= TILE_HEADER_HEIGHT;
            stream_rect.h += TILE_HEADER_HEIGHT;
            stream_rect.w += 1;
            draw_rect(stream_rect);

            std::vector<rgb_per_distance> rgb_per_distance_vec;
            std::vector<float> distances;
            if (streams[stream].show_map_ruler &&
                RS2_STREAM_DEPTH == stream_mv.profile.stream_type() &&
                RS2_FORMAT_Z16 == stream_mv.profile.format() &&
                sample_ruler( stream, streams[stream], rgb_per_distance_vec, distances ))
            {
                static const std::string depth_units = "m";
                auto bounds = calculate_ruler_bounds(std::move(distances),
                                                     streams[stream]);
                draw_color_ruler(active_mouse, streams[stream], stream_rect,
                                 rgb_per_distance_vec, bounds, depth_units);
            }

            if (stream_mv.profile.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD
                || stream_mv.profile.stream_type() == RS2_STREAM_SEGMENTATION)
            {
                float top = stream_rect.y + 50;
                if (streams[stream].show_stream_details)
                    top = streams[stream].curr_info_rect.y + streams[stream].curr_info_rect.h + 10;
                // The mask legend lists only the classes its Class option enables
                int classes = -1;
                auto cls = stream_mv.dev->options_metadata.find( RS2_OPTION_SEGMENTATION_CLASS );
                if( cls != stream_mv.dev->options_metadata.end() )
                    classes = int( cls->second.value_as_float() );
                draw_label_legend(stream_rect.x + stream_rect.w - 10, top, true, false, stream_mv.profile.stream_type(), classes);
            }
        }

        // Re-arrange mode: outline the tiles and show drag-to-swap feedback. The grab area
        // includes the title bar strip above the frame, so the outlines do too.
        if (reorder_mode)
        {
            for (auto&& kvp : layout)
            {
                glColor3f(light_blue.x, light_blue.y, light_blue.z);
                draw_rect(tile_grab_rect(kvp.second).grow(-3), 1);
            }

            if (_is_dragging_stream && _dragged_stream != -1)
            {
                // The tile being dragged
                auto src = layout.find(_dragged_stream);
                if (src != layout.end())
                {
                    glColor3f(light_grey.x, light_grey.y, light_grey.z);
                    draw_rect(tile_grab_rect(src->second).grow(-3), 3);
                }

                // The drop target under the cursor (frame or its title bar)
                for (auto&& kvp : layout)
                {
                    if (kvp.first != _dragged_stream && tile_grab_rect(kvp.second).contains(mouse.cursor))
                    {
                        glColor3f(light_blue.x, light_blue.y, light_blue.z);
                        draw_rect(tile_grab_rect(kvp.second).grow(-3), 4);
                        break;
                    }
                }

                // A small ghost rectangle that follows the cursor
                if (src != layout.end())
                {
                    auto gw = src->second.w * 0.4f;
                    auto gh = src->second.h * 0.4f;
                    rect ghost{ mouse.cursor.x - gw / 2.f, mouse.cursor.y - gh / 2.f, gw, gh };
                    glColor3f(white.x, white.y, white.z);
                    draw_rect(ghost, 2);
                }
            }
            glColor3f(1.f, 1.f, 1.f);
        }
    }

    void viewer_model::render_3d_view(const rect& viewer_rect, ux_window& win,
        std::shared_ptr<texture_buffer> texture, rs2::points points, rs2::labeled_points labeled_points)
    {
        auto top_bar_height = 60.f;

        if (points)
        {
            last_points = points;
        }
        if (texture)
        {
            last_texture = texture;
        }

        if (labeled_points)
        {
            last_labeled_points = labeled_points;
        }

        auto bottom_y = win.framebuf_height() - viewer_rect.y - viewer_rect.h;

        glViewport(static_cast<GLint>(non_negative(viewer_rect.x)), static_cast<GLint>(non_negative(bottom_y)),
            static_cast<GLsizei>(non_negative(viewer_rect.w)), static_cast<GLsizei>(non_negative(viewer_rect.h - top_bar_height)));

        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        clear_gl_errors();

        glLoadIdentity();

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        const auto aspect = non_negative( viewer_rect.w )
            / std::max( 1.f, non_negative( win.framebuf_height() ) );
        gluPerspective( 45, aspect > 0.f ? aspect : 1.f, 0.001f, 100.0f );
        matrix4 perspective_mat;
        glGetFloatv(GL_PROJECTION_MATRIX, perspective_mat);
        glPopMatrix();

        check_gl_error();

        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadMatrixf((float*)perspective_mat.mat);

        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixf(view);

        matrix4 view_mat;
        memcpy(&view_mat, view, sizeof(matrix4));

        // The live cloud and the camera model are in the camera frame: while a pose runs, place them where the camera is
        matrix4 cloud_view = view_mat;
        auto const pose_stream = get_visible_pose_stream();
        float pose[16];
        if( pose_stream && pose_stream->texture->tracker_pose.get_pose_matrix( pose ) )
        {
            glMatrixMode( GL_MODELVIEW );
            glPushMatrix();
            glLoadMatrixf( view_mat );
            glMultMatrixf( pose );
            glGetFloatv( GL_MODELVIEW_MATRIX, cloud_view );
            glPopMatrix();
        }

        glDisable(GL_TEXTURE_2D);

        glEnable(GL_DEPTH_TEST);

        glDepthMask(GL_FALSE);
        if (show_skybox) _skybox.render(pos);
        glDepthMask(GL_TRUE);

        auto r1 = matrix4::identity();
        auto r2 = matrix4::identity();

        if (draw_plane && !paused)
        {
            glPushAttrib(GL_LINE_BIT);
            glLineWidth(2);
            glBegin(GL_LINES);

            if (is_valid(roi_rect))
            {
                glColor4f(yellow.x, yellow.y, yellow.z, 1.f);

                auto rects = subdivide(roi_rect);
                for (auto&& r : rects)
                {
                    for (int i = 0; i < 4; i++)
                    {
                        auto j = (i + 1) % 4;
                        glVertex3f(r[i].x, r[i].y, r[i].z);
                        glVertex3f(r[j].x, r[j].y, r[j].z);
                    }
                }
            }

            glEnd();
            glPopAttrib();
        }

        {
            float tiles = 24;
            if (!metric_system) tiles *= 1.f / FEET_TO_METER;

            glTranslatef(0, 0, -1);
            glLineWidth(1);

            // Render "floor" grid
            glBegin(GL_LINES);

            auto T = tiles * 0.5f;

            if (!metric_system) T *= FEET_TO_METER;

            for (int i = 0; i <= ceil(tiles); i++)
            {
                float I = float(i);
                if (!metric_system) I *= FEET_TO_METER;

                if (i == tiles / 2) glColor4f(0.7f, 0.7f, 0.7f, 1.f);
                else glColor4f(0.4f, 0.4f, 0.4f, 1.f);

                glVertex3f(I - T, 1, -T);
                glVertex3f(I - T, 1, T);
                glVertex3f(-T, 1, I - T);
                glVertex3f(T, 1, I - T);
            }
            glEnd();
        }

        check_gl_error();

        // A pose draws its own origin, so the sensor-origin axes would be a third set
        if (!_pc_selected && !pose_stream)
        {
            glMatrixMode(GL_MODELVIEW);
            glPushMatrix();
            glLoadMatrixf(r1 * view_mat);
            texture_buffer::draw_axes(0.4f, 1);
            glPopMatrix();
        }

        if( pose_stream )
        {
            glMatrixMode( GL_MODELVIEW );
            glPushMatrix();
            glLoadMatrixf( r1 * view_mat );
            pose_stream->texture->tracker_pose.draw_3d( show_pose_frustum );
            glPopMatrix();
        }

        check_gl_error();

        glColor4f(1.f, 1.f, 1.f, 1.f);

        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadMatrixf(r1 * cloud_view);
        if (draw_frustrum && last_points)
        {
            glLineWidth(1.f);
            glBegin(GL_LINES);

            auto intrin = last_points.get_profile().as<video_stream_profile>().get_intrinsics();

            if (_pc_selected) glColor4f(light_blue.x, light_blue.y, light_blue.z, 0.5f);
            else glColor4f(sensor_bg.x, sensor_bg.y, sensor_bg.z, 0.5f);

            for (float d = 1; d < 6; d += 2)
            {
                auto get_point = [&](float x, float y) -> float3
                {
                    float point[3];
                    float pixel[2]{ x, y };
                    rs2_deproject_pixel_to_point(point, &intrin, pixel, d);
                    glVertex3f(0.f, 0.f, 0.f);
                    glVertex3fv(point);
                    return{ point[0], point[1], point[2] };
                };

                auto top_left = get_point(0, 0);
                auto top_right = get_point(static_cast<float>(intrin.width), 0);
                auto bottom_right = get_point(static_cast<float>(intrin.width), static_cast<float>(intrin.height));
                auto bottom_left = get_point(0, static_cast<float>(intrin.height));

                glVertex3fv(&top_left.x); glVertex3fv(&top_right.x);
                glVertex3fv(&top_right.x); glVertex3fv(&bottom_right.x);
                glVertex3fv(&bottom_right.x); glVertex3fv(&bottom_left.x);
                glVertex3fv(&bottom_left.x); glVertex3fv(&top_left.x);
            }

            glEnd();

            glColor4f(1.f, 1.f, 1.f, 1.f);
        }

        check_gl_error();

        bool host_picked = false;
        if (last_points && last_texture)
        {
            auto vf_profile = last_points.get_profile().as<video_stream_profile>();
            // Non-linear correspondence customized for non-flat surface exploration

            if (vf_profile.width() <= 0)
                throw std::runtime_error("Profile width must be greater than 0.");

            glPointSize(std::sqrt(viewer_rect.w / vf_profile.width()));

            auto tex = last_texture->get_gl_handle();
            glBindTexture(GL_TEXTURE_2D, tex);
            glEnable(GL_TEXTURE_2D);

            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, texture_border_mode);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texture_border_mode);

            _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_FILLED, selected_shader != shader_type::points ? 1.f : 0.f);
            _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_SHADED, selected_shader == shader_type::diffuse ? 1.f : 0.f);

            _pc_renderer.set_matrix(RS2_GL_MATRIX_CAMERA, r2 * cloud_view);
            _pc_renderer.set_matrix(RS2_GL_MATRIX_PROJECTION, perspective_mat);

            _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_SELECTED, _pc_selected ? 1.f : 0.f);

            auto viewport_rect = viewer_rect;

            auto cursor = win.get_mouse().cursor;
            auto scaled_cursor = cursor;
            scaled_cursor.x *= win.get_scale_factor();
            scaled_cursor.y *= win.get_scale_factor();
            if (viewport_rect.contains(scaled_cursor))
            {
                _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_PICK, 1.f);
                _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_SCALE_FACTOR, win.get_scale_factor());

                _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_X, cursor.x);
                _pc_renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_Y, win.framebuf_height() / win.get_scale_factor() - cursor.y);
            }

            // Render Point-Cloud
            last_points.apply_filter(_pc_renderer);

            if (_pc_renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_ID) > 0.f)
            {
                float3 p {
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_X),
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_Y),
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_Z),
                };
                float3 normal {
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_X),
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_Y),
                    _pc_renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_Z),
                };
                on_point_picked(win, p, normal);
                host_picked = true;

                //try_select_pointcloud(win);
            }

            glDisable(GL_TEXTURE_2D);

            _cam_renderer.set_matrix(RS2_GL_MATRIX_CAMERA, r2 * cloud_view);
            _cam_renderer.set_matrix(RS2_GL_MATRIX_PROJECTION, perspective_mat);

            if (streams.find(selected_depth_source_uid) != streams.end())
            {
                auto source_frame = streams[selected_depth_source_uid].texture->get_last_frame();
                if (source_frame)
                {
                    glDisable(GL_DEPTH_TEST);
                    glEnable(GL_BLEND);

                    glBlendFunc(GL_ONE, GL_ONE);

                    // _cam_renderer.set_option(gl::camera_renderer::OPTION_SELECTED, _pc_selected ? 1.f : 0.f);

                    // if (viewer_rect.contains(cursor))
                    // {
                    //     _cam_renderer.set_option(gl::camera_renderer::OPTION_MOUSE_PICK, 1.f);
                    //     _cam_renderer.set_option(gl::camera_renderer::OPTION_MOUSE_X, cursor.x);
                    //     _cam_renderer.set_option(gl::camera_renderer::OPTION_MOUSE_Y, cursor.y);
                    // }

                    // only display camera when it does not occlude point cloud
                    origin_occluded.add_value(_pc_renderer.get_option(gl::pointcloud_renderer::OPTION_ORIGIN_PICKED) <= 0.f);
                    _cam_renderer.set_option(RS2_OPTION_FILTER_MAGNITUDE, powf(origin_occluded.get_stat(), 2.f));
                    source_frame.apply_filter(_cam_renderer);

                    // if (_cam_renderer.get_option(gl::camera_renderer::OPTION_WAS_PICKED) > 0.f)
                    // {
                    //     try_select_pointcloud(win);
                    // }

                    glDisable(GL_BLEND);
                    glEnable(GL_DEPTH_TEST);
                }
            }
        }

        check_gl_error();

        // HKR clouds: the same renderer as the host cloud (shading, picking, measure); the first cloud that picks
        // a point under the cursor wins
        bool picked = host_picked;
        if (last_device_points)
        {
            prepare_device_cloud();
            auto profile = _device_pc_host_points ? _device_pc_host_points.get_profile().as<video_stream_profile>()
                                                  : video_stream_profile();
            auto tex = device_cloud_texture();
            if (profile && profile.width() > 0 && tex)
                picked |= render_hkr_cloud(_device_pc_renderer, _device_pc_host_points, *tex,
                                           std::sqrt(viewer_rect.w / profile.width()), viewer_rect, win,
                                           r2 * cloud_view, perspective_mat, !picked);
        }

        if (last_labeled_points)
        {
            prepare_labeled_cloud();
            auto profile = _lpcl_host_points ? _lpcl_host_points.get_profile().as<video_stream_profile>()
                                             : video_stream_profile();
            auto lpcl_tex = labeled_cloud_texture();
            if (profile && profile.width() > 0 && lpcl_tex)
            {
                float point_size = std::sqrt(viewer_rect.w / profile.width());
                if (selected_lpc_points_size == lpc_points_size::lpc_medium)
                    point_size *= 3.f;
                else if (selected_lpc_points_size == lpc_points_size::lpc_large)
                    point_size *= 5.f;
                picked |= render_hkr_cloud(_lpcl_renderer, _lpcl_host_points, *lpcl_tex, point_size, viewer_rect, win,
                                           r2 * cloud_view, perspective_mat, !picked);
            }

            glPushMatrix();
            draw_3d_labeled_points(viewer_rect, last_labeled_points);  // safety zones
            glPopMatrix();

            if (_lpcl_tex_uid < 0)  // drawn in label colors; viewer_rect is in framebuffer pixels, the legend in window pixels
            {
                const float sx = float(win.width()) / win.framebuf_width(), sy = float(win.height()) / win.framebuf_height();
                draw_label_legend((viewer_rect.x + 10) * sx, (viewer_rect.y + viewer_rect.h - 10) * sy, false, true);
            }
        }

        _measurements.draw(win);

        glPopMatrix();

        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();

        glDisable(GL_DEPTH_TEST);

        if (ImGui::GetIO().KeysDown[ImGuiKey_R])
        {
            reset_camera();
        }
    }

    stream_model * viewer_model::get_visible_pose_stream()
    {
        for( auto && s : streams )
            if( s.second.is_stream_visible() && s.second.profile.stream_type() == RS2_STREAM_POSE && s.second.texture )
                return &s.second;
        return nullptr;
    }

    bool viewer_model::should_render_frame(const rs2::stream_model& model) const
    {
        if (model.profile.stream_type() == RS2_STREAM_SAFETY)
            return false;

        return true;
    }

    void viewer_model::show_top_bar(ux_window& window, const rect& viewer_rect, const device_models_list& devices)
    {
        auto flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
            ImGuiWindowFlags_NoSavedSettings;

        ImGui::SetNextWindowPos({ panel_width, 0 });
        ImGui::SetNextWindowSize({ window.width() - panel_width, panel_y });

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, button_color);
        ImGui::Begin("Toolbar Panel", nullptr, flags);

        ImGui::PushFont(window.get_large_font());
        ImGui::PushStyleColor(ImGuiCol_Border, black);

        // The re-arrange-tiles toggle always occupies a slot immediately to the left of the
        // Settings button. It is enabled in 2D view and disabled (greyed out) in 3D view.
        const int rearrange_slot = 1;
        int buttons = (window.is_fullscreen() ? 4 : 3) + rearrange_slot;

        ImGui::SetCursorPosX(window.width() - panel_width - panel_y * (buttons));
        ImGui::PushStyleColor(ImGuiCol_Text, is_3d_view ? light_grey : light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, is_3d_view ? light_grey : light_blue);
        if (ImGui::Button("2D", { panel_y, panel_y }))
        {
            is_3d_view = false;
            config_file::instance().set(configurations::viewer::is_3d_view, is_3d_view);
        }
        ImGui::PopStyleColor(2);
        ImGui::SameLine();

        ImGui::SetCursorPosX(window.width() - panel_width - panel_y * (buttons - 1));
        auto pos1 = ImGui::GetCursorScreenPos();

        ImGui::PushStyleColor(ImGuiCol_Text, !is_3d_view ? light_grey : light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, !is_3d_view ? light_grey : light_blue);
        if (ImGui::Button("3D", { panel_y,panel_y }))
        {
            is_3d_view = true;
            config_file::instance().set(configurations::viewer::is_3d_view, is_3d_view);
            update_3d_camera(window, viewer_rect, true);
        }

        ImGui::PopStyleColor(2);
        ImGui::SameLine();

        // Re-arrange tiles toggle, placed next to the Settings button. Disabled in 3D view.
        {
            ImGui::SetCursorPosX(window.width() - panel_width - panel_y * (buttons - 2));
            ImGui::BeginDisabled(is_3d_view);
            ImGui::PushStyleColor(ImGuiCol_Text, allow_streams_reorder ? light_blue : light_grey);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, allow_streams_reorder ? light_blue : light_grey);
            if (ImGui::Button(textual_icons::up_down_left_right, { panel_y, panel_y }))
            {
                allow_streams_reorder = !allow_streams_reorder;
            }
            ImGui::PopStyleColor(2);
            ImGui::EndDisabled();
            if (!is_3d_view && ImGui::IsItemHovered())
            {
                // Match the Settings tooltip font (base font, not the large toolbar font)
                ImGui::PushFont(window.get_font());
                RsImGui::CustomTooltip("%s", allow_streams_reorder
                    ? "Re-arrange tiles: ON - drag a stream tile onto another to swap them.\nArrangement is saved per camera."
                    : "Re-arrange tiles - drag stream tiles to swap their positions.\nArrangement is saved per camera.");
                ImGui::PopFont();
                window.link_hovered();
            }
            ImGui::SameLine();
        }

        ImGui::SetCursorPosX(window.width() - panel_width - panel_y * (buttons - 2 - rearrange_slot));

        static bool settings_open = false;
        ImGui::PushStyleColor(ImGuiCol_Text, !settings_open ? light_grey : light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, !settings_open ? light_grey : light_blue);

        if (ImGui::Button(textual_icons::cog, { panel_y,panel_y }))
        {
            ImGui::OpenPopup("More Options");
        }
        ImGui::PopFont();
        if (ImGui::IsItemHovered())
        {
            RsImGui::CustomTooltip("%s", "More Options...");
        }

        if (window.is_fullscreen())
        {
            ImGui::SameLine();
            ImGui::SetCursorPosX(window.width() - panel_width - panel_y * (buttons - 4 - rearrange_slot));

            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_color);
            ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, light_red);
            if (ImGui::Button(textual_icons::power_off, { panel_y,panel_y }))
            {
                exit(0);
            }
            if (ImGui::IsItemHovered())
            {
                RsImGui::CustomTooltip("Exit the App");
                window.link_hovered();
            }
            ImGui::PopStyleColor(3);
        }


        ImGui::PushStyleColor(ImGuiCol_Text, black);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, almost_white_bg);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 5));

        ImGui::PushFont(window.get_font());

        const char* menu_items[] = { "Report Issue", "RS Store", "Settings", "About" };
        bool open_settings_popup = false;
        bool open_about_popup = false;

        ImGui::SetNextWindowPos({ window.width() - 130, panel_y });
        auto separator_height = 2;
        auto menu_items_len = sizeof( menu_items ) / sizeof( menu_items[0] );
        auto popup_height = ( ImGui::GetTextLineHeightWithSpacing() + 2 ) * menu_items_len + separator_height;
        ImVec2 popup_size = { 6.f * window.get_font_size(), popup_height };
        ImGui::SetNextWindowSize( popup_size );

        if (ImGui::BeginPopup("More Options"))
        {
            settings_open = true;

            if( ImGui::Selectable( menu_items[0] ) )
            {
                open_issue(devices);
            }

            if( ImGui::Selectable( menu_items[1] ) )
            {
                open_url("https://store.realsenseai.com/");
            }

            if( ImGui::Selectable( menu_items[2] ) )
            {
                open_settings_popup = true;
            }

            ImGui::Separator();

            if( ImGui::Selectable( menu_items[3] ) )
            {
                open_about_popup = true;
            }

            ImGui::EndPopup();
        }
        else
        {
            settings_open = false;
        }

        static config_file temp_cfg;
        static bool reload_required = false;
        static bool refresh_required = false;
        static bool refresh_updates = false;

        static int tab = 0;

        if (open_settings_popup)
        {
            _measurements.disable();
            temp_cfg = config_file::instance();
            ImGui::OpenPopup(menu_items[2]);
            reload_required = false;
            refresh_required = false;
            tab = config_file::instance().get_or_default(configurations::viewer::settings_tab, 0);
        }

        {
            float w  = window.width()  * 0.6f;
            float h  = window.height() * 0.6f;
            float x0 = window.width()  * 0.2f;
            float y0 = window.height() * 0.2f;
            ImGui::SetNextWindowPos({ x0, y0 });
            ImGui::SetNextWindowSize({ w, h });

            flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;

            RsImGui_ScopePushFont(window.get_font());
            ImGui::PushStyleColor(ImGuiCol_PopupBg, sensor_bg);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
            ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(15, 15));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 1);

            if (ImGui::BeginPopupModal(menu_items[2], nullptr, flags))
            {
                if (ImGui::IsWindowHovered()) window.set_hovered_over_input();

                ImGui::SetCursorScreenPos({ (float)(x0 + w / 2 - 280), (float)(y0 + 27) });
                ImGui::PushStyleColor(ImGuiCol_Button, sensor_bg);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sensor_bg);
                ImGui::PushFont(window.get_large_font());

                ImGui::PushStyleColor(ImGuiCol_Text, tab != 0 ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, tab != 0 ? light_grey : light_blue);
                if (ImGui::Button("Playback & Record", { 170, 30}))
                {
                    tab = 0;
                    config_file::instance().set(configurations::viewer::settings_tab, tab);
                    temp_cfg.set(configurations::viewer::settings_tab, tab);
                }
                ImGui::PopStyleColor(2);
                ImGui::SameLine();

                ImGui::PushStyleColor(ImGuiCol_Text, tab != 1 ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, tab != 1 ? light_grey : light_blue);
                if (ImGui::Button("Performance", { 150, 30}))
                {
                    tab = 1;
                    config_file::instance().set(configurations::viewer::settings_tab, tab);
                    temp_cfg.set(configurations::viewer::settings_tab, tab);
                }
                ImGui::PopStyleColor(2);
                ImGui::SameLine();

                ImGui::PushStyleColor(ImGuiCol_Text, tab != 2 ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, tab != 2 ? light_grey : light_blue);
                if (ImGui::Button("General", { 100, 30}))
                {
                    tab = 2;
                    config_file::instance().set(configurations::viewer::settings_tab, tab);
                    temp_cfg.set(configurations::viewer::settings_tab, tab);
                }
                ImGui::PopStyleColor(2);
#ifdef BUILD_WITH_LIBCURL
                // One "Online Services" tab hosting both curl-backed features (updates + usage stats);
                // each section renders only if its feature is compiled in.
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Text, tab != 3 ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, tab != 3 ? light_grey : light_blue);
                if (ImGui::Button("Online Services", { 160, 30 }))
                {
                    tab = 3;
                    config_file::instance().set(configurations::viewer::settings_tab, tab);
                    temp_cfg.set(configurations::viewer::settings_tab, tab);
                }
                ImGui::PopStyleColor(2);
#endif

                ImGui::PopFont();
                ImGui::PopStyleColor(2); // button color

                ImGui::SetCursorScreenPos({ (float)(x0 + 15), (float)(y0 + 65) });
                ImGui::Separator();
                ImGui::PushStyleColor(ImGuiCol_Text, white);
                ImGui::PushStyleColor(ImGuiCol_PopupBg, dark_window_background);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 5));
                ImVec2 child_size = ImVec2(0, ImGui::GetContentRegionAvail().y-50);
                if (ImGui::BeginChild("ScrollableRegion", child_size, true, ImGuiWindowFlags_AlwaysVerticalScrollbar))
                {
                if (tab == 0)
                {
                    int recording_setting = temp_cfg.get(configurations::record::file_save_mode);
                    ImGui::Text("When starting a new recording:");
                    if (ImGui::RadioButton("Select filename automatically", recording_setting == 0))
                    {
                        recording_setting = 0;
                        temp_cfg.set(configurations::record::file_save_mode, recording_setting);
                    }
                    if (ImGui::RadioButton("Ask me every time", recording_setting == 1))
                    {
                        recording_setting = 1;
                        temp_cfg.set(configurations::record::file_save_mode, recording_setting);
                    }
                    ImGui::Text("Default recording folder: ");
                    ImGui::SameLine();
                    static char path[256];
                    memset(path, 0, 256);
                    std::string path_str = temp_cfg.get(configurations::record::default_path);
                    memcpy(path, path_str.c_str(), std::min(255, (int)path_str.size()));

                    if (ImGui::InputText("##default_record_path", path, 255))
                    {
                        path_str = path;
                        temp_cfg.set(configurations::record::default_path, path_str);
                    }

                    ImGui::Separator();

                    ImGui::Text("ROS-bag Compression:");
                    int recording_compression = temp_cfg.get(configurations::record::compression_mode);
                    if (ImGui::RadioButton("Always Compress (smaller file size, might cause frame drops)", recording_compression == 0))
                    {
                        recording_compression = 0;
                        temp_cfg.set(configurations::record::compression_mode, recording_compression);
                    }
                    if (ImGui::RadioButton("Never Compress (larger file size)", recording_compression == 1))
                    {
                        recording_compression = 1;
                        temp_cfg.set(configurations::record::compression_mode, recording_compression);
                    }
                    if (ImGui::RadioButton("Use device defaults", recording_compression == 2))
                    {
                        recording_compression = 2;
                        temp_cfg.set(configurations::record::compression_mode, recording_compression);
                    }
                }

                if (tab == 1)
                {
                    // Font oversample slider
                    int font_samples = temp_cfg.get(configurations::performance::font_oversample);
                    ImGui::Text("Font Samples: ");
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Increased font samples produce nicer text, but require more GPU memory, sometimes resulting in boxes instead of font characters");

                    ImGui::SameLine();
                    ImGui::PushItemWidth(80);
                    float slider_position_x = ImGui::GetCursorPosX();

                    if (ImGui::SliderInt("##font_samples", &font_samples, 1, 8))
                    {
                        reload_required = true;
                        temp_cfg.set(configurations::performance::font_oversample, font_samples);
                    }
                    ImGui::PopItemWidth();

                    // Font slider
                    int font_size = temp_cfg.get( configurations::window::font_size );
                    ImGui::Text( "Font Size: " );
                    if( ImGui::IsItemHovered() )
                        RsImGui::CustomTooltip( "Viewer Font Size" );
                    
                    ImGui::SameLine();
                    ImGui::PushItemWidth( 80 );
                    ImGui::SetCursorPosX( slider_position_x );

                    if( ImGui::SliderInt( "##font_size", &font_size, 16, 20 ) )
                    {
                        reload_required = true;
                        temp_cfg.set( configurations::window::font_size, font_size );
                    }
                    ImGui::PopItemWidth();

#ifndef __APPLE__ // Not available at the moment on Mac
                    bool gpu_rendering = temp_cfg.get(configurations::performance::glsl_for_rendering);
                    if (ImGui::Checkbox("Use GLSL for Rendering", &gpu_rendering))
                    {
                        refresh_required = true;
                        temp_cfg.set(configurations::performance::glsl_for_rendering, gpu_rendering);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Using OpenGL 3 shaders is a widely supported way to boost rendering speeds on modern GPUs.");

                    bool gpu_processing = temp_cfg.get(configurations::performance::glsl_for_processing);
                    if (ImGui::Checkbox("Use GLSL for Processing", &gpu_processing))
                    {
                        refresh_required = true;
                        temp_cfg.set(configurations::performance::glsl_for_processing, gpu_processing);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Using OpenGL 3 shaders for depth data processing can reduce CPU utilisation.");

                    if (gpu_processing && !gpu_rendering)
                    {
                        ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
                        std::string excl_icon_str = std::string(rsutils::string::from()
                            << textual_icons::exclamation_triangle
                            << " Using GLSL for processing but not for rendering can reduce CPU utilisation, but is likely to hurt overall performance!");
                        ImGui::Text("%s", excl_icon_str.c_str());
                        ImGui::PopStyleColor();
                    }
#endif
                    bool msaa = temp_cfg.get(configurations::performance::enable_msaa);
                    if (ImGui::Checkbox("Enable Multisample Anti-Aliasing (MSAA)", &msaa))
                    {
                        reload_required = true;
                        temp_cfg.set(configurations::performance::enable_msaa, msaa);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("MSAA will improve the rendering quality of edges at expense of greater GPU memory utilisation.");

                    if (msaa)
                    {
                        int samples = temp_cfg.get(configurations::performance::msaa_samples);
                        ImGui::Text("MSAA Samples: "); ImGui::SameLine();
                        ImGui::PushItemWidth(160);
                        if (ImGui::SliderInt("##samples", &samples, 2, 16))
                        {
                            reload_required = true;
                            temp_cfg.set(configurations::performance::msaa_samples, samples);
                        }
                        ImGui::PopItemWidth();
                    }

                    bool show_fps = temp_cfg.get(configurations::performance::show_fps);
                    if (ImGui::Checkbox("Show Application FPS (rendering FPS)", &show_fps))
                    {
                        reload_required = true;
                        temp_cfg.set(configurations::performance::show_fps, show_fps);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Show application refresh rate in window title\nThis rate is unrelated to camera FPS and measures application responsivness");


                    bool vsync = temp_cfg.get(configurations::performance::vsync);
                    if (ImGui::Checkbox("Enable VSync", &vsync))
                    {
                        reload_required = true;
                        temp_cfg.set(configurations::performance::vsync, vsync);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Vertical sync will try to synchronize application framerate to the monitor refresh-rate (usually limiting the framerate to 60)");

                    bool fullscreen = temp_cfg.get(configurations::window::is_fullscreen);
                    if (ImGui::Checkbox("Fullscreen (F8)", &fullscreen))
                    {
                        reload_required = true;
                        temp_cfg.set(configurations::window::is_fullscreen, fullscreen);
                    }

                    bool show_skybox = temp_cfg.get(configurations::performance::show_skybox);
                    if (ImGui::Checkbox("Show Skybox in 3D View", &show_skybox))
                    {
                        temp_cfg.set(configurations::performance::show_skybox, show_skybox);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("When enabled, this option provides background to the 3D view, instead of leaving it blank.\nThis is purely cosmetic");

                    bool enable_occlusion_invalidation = temp_cfg.get(configurations::performance::occlusion_invalidation);
                    if (ImGui::Checkbox("Perform Occlusion Invalidation", &enable_occlusion_invalidation))
                    {
                        temp_cfg.set(configurations::performance::occlusion_invalidation, enable_occlusion_invalidation);
                    }
                    if (ImGui::IsItemHovered())
                        RsImGui::CustomTooltip("Occlusions are a natural side-effect of having multiple sensors\nWhen this option is enabled, the SDK will filter out occluded pixels");
                }

                if( tab == 2 )
                {
                    ImGui::Text( "Units of Measurement: " );
                    ImGui::SameLine();

                    int metric_system = temp_cfg.get( configurations::viewer::metric_system );
                    std::vector<std::string> unit_systems;
                    unit_systems.push_back( "Imperial System" );
                    unit_systems.push_back( "Metric System" );

                    ImGui::PushItemWidth( 150 );
                    if( draw_combo_box( "##units_system", unit_systems, metric_system ) )
                    {
                        temp_cfg.set( configurations::viewer::metric_system, metric_system );
                    }
                    ImGui::PopItemWidth();

                    ImGui::Separator();

                    ImGui::Text( "librealsense has built-in logging capabilities." );
                    ImGui::Text( "Logs may contain API calls, timing of frames, OS error messages and file-system links, but no actual frame content." );

                    bool log_to_console = temp_cfg.get( configurations::viewer::log_to_console );
                    if( _disable_log_to_console )
                        ImGui::PushStyleVar( ImGuiStyleVar_Alpha, 0.6f );
                    if( ImGui::Checkbox( "Output librealsense log to console", &log_to_console ) )
                        temp_cfg.set( configurations::viewer::log_to_console, log_to_console );
                    if( _disable_log_to_console )
                    {
                        ImGui::PopStyleVar();
                        if( ImGui::IsItemHovered() )
                        {
                            RsImGui::CustomTooltip( "%s", "--debug was specified; this cannot be applied without a restart" );
                        }
                    }
                    bool log_to_file = temp_cfg.get(configurations::viewer::log_to_file);
                    if (ImGui::Checkbox("Output librealsense log to file", &log_to_file))
                    {
                        temp_cfg.set(configurations::viewer::log_to_file, log_to_file);
                    }
                    if (log_to_file)
                    {
                        ImGui::Text("Log file name:");
                        ImGui::SameLine();
                        static char logpath[256];
                        memset(logpath, 0, 256);
                        std::string path_str = temp_cfg.get(configurations::viewer::log_filename);
                        memcpy(logpath, path_str.c_str(), std::min(255, (int)path_str.size()));

                        if (ImGui::InputText("##default_log_path", logpath, 255))
                        {
                            path_str = logpath;
                            temp_cfg.set(configurations::viewer::log_filename, path_str);
                        }
                    }
                    if (log_to_console || log_to_file)
                    {
                        int new_severity = temp_cfg.get(configurations::viewer::log_severity);

                        std::vector<std::string> severities;
                        for (int i = 0; i < RS2_LOG_SEVERITY_COUNT; i++)
                            severities.push_back(rs2_log_severity_to_string((rs2_log_severity)i));

                        ImGui::Text("Minimal log severity:");
                        ImGui::SameLine();

                        ImGui::PushItemWidth(150);
                        if (draw_combo_box("##log_severity", severities, new_severity))
                        {
                            temp_cfg.set(configurations::viewer::log_severity, new_severity);
                        }
                        ImGui::PopItemWidth();
                    }


                    ImGui::Separator();

                    {
                        ImGui::Text("Commands.xml Path:");
                        ImGui::SameLine();
                        static char logpath[256];
                        memset(logpath, 0, 256);
                        std::string path_str = temp_cfg.get(configurations::viewer::commands_xml);
                        memcpy(logpath, path_str.c_str(), std::min(255, (int)path_str.size()));

                        if (ImGui::InputText("##commands_xml_path", logpath, 255))
                        {
                            path_str = logpath;
                            temp_cfg.set(configurations::viewer::commands_xml, path_str);
                        }
                    }

                    {
                        ImGui::Text("FW logs XML file:");
                        ImGui::SameLine();
                        static char logpath[256];
                        memset(logpath, 0, 256);
                        std::string path_str = temp_cfg.get(configurations::viewer::hwlogger_xml);
                        memcpy(logpath, path_str.c_str(), std::min(255, (int)path_str.size()));

                        if (ImGui::InputText("##fw_log_xml_path", logpath, 255))
                        {
                            path_str = logpath;
                            temp_cfg.set(configurations::viewer::hwlogger_xml, path_str);
                        }

                        ImGui::SameLine();
                        if( ImGui::Button( "FW logs XML" ) )
                        {
                            auto ret = file_dialog_open(open_file, "XML file\0*.xml\0", NULL, NULL);
                            if( ret )
                            {
                                memset( logpath, 0, 256 );
                                memcpy( logpath, ret, std::min( 255, static_cast< int >( strlen( ret ) ) ) );
                                path_str = logpath;
                                temp_cfg.set( configurations::viewer::hwlogger_xml, path_str );
                            }
                        }
                    }

                    ImGui::Separator();

                    ImGui::Text("RealSense tools settings capture the state of UI, and not of the hardware:");

                    if (ImGui::Button(" Restore Defaults "))
                    {
                        reload_required = true;
                        temp_cfg = config_file();
                        {
                            namespace cfg = configurations::viewer::viewport_grid_overlay;
                            temp_cfg.set_nested_default( cfg::horizontal_lines, 1   );
                            temp_cfg.set_nested_default( cfg::vertical_lines,   1   );
                            temp_cfg.set_nested_default( cfg::line_width,       1   );
                            temp_cfg.set_nested_default( cfg::line_color_r,     255 );
                            temp_cfg.set_nested_default( cfg::line_color_g,     255 );
                            temp_cfg.set_nested_default( cfg::line_color_b,     255 );
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(" Export Settings "))
                    {
                        auto ret = file_dialog_open(save_file, "JavaScript Object Notation (JSON)\0*.json\0", NULL, NULL);
                        if (ret)
                        {
                            try
                            {
                                std::string filename = ret;
                                filename = rsutils::string::to_lower(filename);
                                if (!ends_with(filename, ".json")) filename += ".json";
                                temp_cfg.save(filename.c_str());
                            }
                            catch (...){}
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button(" Import Settings "))
                    {
                        auto ret = file_dialog_open(open_file, "JavaScript Object Notation (JSON)\0*.json\0", NULL, NULL);
                        if (ret)
                        {
                            try
                            {
                                config_file file(ret);
                                temp_cfg = file;
                                reload_required = true;
                            }
                            catch (...){}
                        }
                    }

                                        
                    ImGui::Separator();
                    ImGui::PopStyleColor();
                    std::string excl_icon_str = rsutils::string::from() << textual_icons::exclamation_triangle
                                                << " The following changes will take effect only after restarting the application";
                    ImGui::Text( "%s", excl_icon_str.c_str() );
                    bool allow_partial_device = temp_cfg.get_nested< bool >( "context.partial-device-allowed", true );
                    if( ImGui::Checkbox( "Allow partial device initialization", &allow_partial_device ) )
                    {
                        temp_cfg.set_nested( "context.partial-device-allowed", allow_partial_device );
                    }
                    if (ImGui::IsItemHovered())
                    {
                        RsImGui::CustomTooltip( "%s", "In case of incomplete device initalization\n"
                                                "allow a device with partial capabilities to be used" );
                    }
                    bool enable_dds = temp_cfg.get_nested<bool>("context.dds.enabled" , false);
                    if( ImGui::Checkbox( "Enable DDS", &enable_dds ) )
                    {
                        temp_cfg.set_nested("context.dds.enabled", enable_dds);
                    }
                    if( enable_dds )
                    {
                        int domain_id = temp_cfg.get_nested< int >( "context.dds.domain", 0 );
                        ImGui::SameLine();
                        ImGui::SetCursorPosX( ImGui::GetCursorPosX() + 50 );
                        ImGui::PushItemWidth( 150.0f );
                        ImGui::Text( "Domain ID" );
                        ImGui::SameLine();
                        if( ImGui::InputInt( "##Domain ID", &domain_id ) )
                        {
                            if( domain_id < 0 )
                                domain_id = 0;
                            else if( domain_id > 232 )
                                domain_id = 232;
                            temp_cfg.set_nested("context.dds.domain", domain_id);
                        }
                    }
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.7f, 0.7f, 0.7f, 0.8f));
                }

                if (tab == 3)
                {
#ifdef CHECK_FOR_UPDATES
                    ImGui::Text("%s", "SW/FW Updates From Server:");
                    if (ImGui::IsItemHovered())
                    {
                        RsImGui::CustomTooltip("%s", "Select the server URL of the SW/FW updates information");
                    }
                    ImGui::SameLine();

                    static bool official_url(temp_cfg.get(configurations::update::sw_updates_official_server));
                    static char custom_url[256] = { 0 };
                    static std::string url_str = (temp_cfg.get(configurations::update::sw_updates_url));
                    memcpy(custom_url, url_str.c_str(), std::min(255, (int)url_str.size()));
                    if (ImGui::RadioButton("Official Server", official_url))
                    {
                        official_url = true;
                        temp_cfg.set(configurations::update::sw_updates_url, server_versions_db_url);
                        temp_cfg.set(configurations::update::sw_updates_official_server, true);
                    }
                    ImGui::SameLine();
                    if (ImGui::RadioButton("Custom Server", !official_url))
                    {
                        official_url = false;
                        temp_cfg.set(configurations::update::sw_updates_official_server, false);
                        
                        // Load last saved custom URL
                        url_str = custom_url;
                        temp_cfg.set(configurations::update::sw_updates_url, url_str);

                    }
                    if (ImGui::IsItemHovered())
                    {
                        RsImGui::CustomTooltip("%s", "Add file:// prefix to use a local DB file ");
                    }

                    if (!official_url)
                    {
                        if (ImGui::InputText("##custom_server_url", custom_url, 255))
                        {
                            url_str = custom_url;
                            temp_cfg.set(configurations::update::sw_updates_url, url_str);
                        }
                    }

                    ImGui::Separator();
#endif

#ifdef ENABLE_STATS
                    ImGui::Text("Real User Monitoring (RUM)");
                    ImGui::Text("Anonymous usage statistics are collected locally. Cloud upload happens only with your consent.");

                    bool cloud_enabled = temp_cfg.get_or_default(configurations::stats::rum_cloud_enabled, false);
                    if (ImGui::Checkbox("Enable anonymous cloud upload", &cloud_enabled))
                        temp_cfg.set(configurations::stats::rum_cloud_enabled, cloud_enabled);

                    if (ImGui::Button("Export RUM data..."))
                    {
                        // The accumulated on-disk report (prior sessions); the live session is not
                        // persisted until this context is destroyed, so it isn't included here. Skip
                        // if there's no usage yet (missing file, or a post-upload reset stub).
                        if (!_rum_uploader.saved_report_has_usage())
                            not_model->add_notification({ "No RUM report saved yet", RS2_LOG_SEVERITY_INFO,
                                RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR });
                        else if (auto ret = file_dialog_open(save_file, "JSON\0*.json\0", NULL, NULL))
                        {
                            try
                            {
                                std::ofstream(ret) << _rum_uploader.saved_report();
                            }
                            catch (const std::exception& e) { LOG_ERROR("RUM export failed: " << e.what()); }
                        }
                    }
                    ImGui::SameLine();
                    // TODO: "Upload now" (and rum_uploader::upload_async) is a testing affordance to send
                    // the accumulated on-disk report on demand; boot upload is the product path. Drop it once RUM is fully merged.
                    // Gate on the saved consent, not the checkbox: upload() reads the persisted value,
                    // so the button must stay disabled until the choice is applied (OK/Apply).
                    bool consent_saved = config_file::instance().get_or_default(configurations::stats::rum_cloud_enabled, false);
                    RsImGui::RsImButton([&]() {
                        if (ImGui::Button("Upload now"))
                        {
                            if (!_rum_uploader.saved_report_has_usage())
                                not_model->add_notification({ "No RUM report saved yet", RS2_LOG_SEVERITY_INFO,
                                    RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR });
                            else
                                // Off the UI thread; the uploader skips if one is already in flight.
                                // Capture not_model by value so the callback (on the upload thread) stays valid.
                                _rum_uploader.upload_async(_rum_uploader.saved_report(),
                                    [not_model = not_model](bool ok) {
                                        not_model->add_notification({ ok ? "RUM report uploaded" : "RUM upload failed",
                                            ok ? RS2_LOG_SEVERITY_INFO : RS2_LOG_SEVERITY_ERROR,
                                            RS2_NOTIFICATION_CATEGORY_UNKNOWN_ERROR });
                                    });
                        }
                    }, !consent_saved);
                    // AllowWhenDisabled: the button is disabled until consent is applied, but the
                    // hint explaining why must still show on hover.
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        RsImGui::CustomTooltip(consent_saved
                            ? "Upload the saved report now"
                            : "Enable cloud upload above and click Apply first");
#endif
                }
                }
                ImGui::EndChild();

                ImGui::Separator();

                ImGui::GetWindowDrawList()->AddRectFilled({ (float)x0, (float)(y0 + h - 60) },
                    { (float)(x0 + w), (float)(y0 + h) }, ImColor(sensor_bg));

                ImGui::SetCursorScreenPos({ (float)(x0 + 15), (float)(y0 + h - 60) });
                if (reload_required)
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
                    std::string excl_icon_str = std::string(rsutils::string::from()
                        << textual_icons::exclamation_triangle
                        << " The application will be restarted in order for new settings to take effect");
                    ImGui::Text("%s", excl_icon_str.c_str());
                    ImGui::PopStyleColor();
                }

                auto apply = [&](){
                    window.on_reload_complete = [this](){
                        _skybox.reset();
                    };
                    if (reload_required) window.reload();
                    else if (refresh_required) window.refresh();
                    update_configuration(&temp_cfg);

                    if (refresh_updates)
                        for (auto&& dev : devices)
                            dev->refresh_notifications(*this);
                };

                ImGui::SetCursorScreenPos({ (float)(x0 + w / 2 - 190), (float)(y0 + h - 30) });
                if (ImGui::Button("OK", ImVec2(120, 0)))
                {
                    ImGui::CloseCurrentPopup();
                    apply();
                }
                if (ImGui::IsItemHovered())
                {
                    RsImGui::CustomTooltip("%s", "Save settings and close");
                }
                ImGui::SameLine();

                auto configs_same = temp_cfg == config_file::instance();
                ImGui::PushStyleColor(ImGuiCol_Text, configs_same ? light_grey : light_blue);
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, configs_same ? light_grey : light_blue);
                if (ImGui::Button("Apply", ImVec2(120, 0)))
                {
                    apply();
                }
                ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered())
                {
                    RsImGui::CustomTooltip("%s", "Save settings");
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(120, 0)))
                {
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemHovered())
                {
                    RsImGui::CustomTooltip("%s", "Close window without saving any changes to the settings");
                }
                ImGui::PopStyleColor(2);
                ImGui::PopStyleVar();
                ImGui::EndPopup();
            }

            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(2);
        }

        if (open_about_popup)
        {
            _measurements.disable();
            ImGui::OpenPopup(menu_items[3]);
        }

        {
            float w = 590.f + window.get_font_size() * 6.f;
            float h = 300.f + window.get_font_size();
            float x0 = (window.width() - w) / 2.f;
            float y0 = (window.height() - h) / 2.f;
            ImGui::SetNextWindowPos({ x0, y0 });
            ImGui::SetNextWindowSize({ w, h });

            flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar;

            RsImGui_ScopePushFont(window.get_font());
            ImGui::PushStyleColor(ImGuiCol_PopupBg, sensor_bg);
            ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
            ImGui::PushStyleColor(ImGuiCol_Text, light_grey);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(15, 15));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 1);

            if (ImGui::BeginPopupModal(menu_items[3], nullptr, flags))
            {
                // splash original width, height
                auto width = 1920;
                auto height = 1080;

                // considering the pixels in which the Realsense logo is within splash image
                ImVec2 uv0 = ImVec2(200.f / width, 300.f / height);
                ImVec2 uv1 = ImVec2(1700.f / width, 600.f / height);

                ImGui::Image((void*)(intptr_t)window.get_splash().get_gl_handle(),
                             ImVec2(w - 30, 100), uv0, uv1);

                auto realsense_pos = ImGui::GetCursorPos();
                ImGui::Text("RealSense is a suite of depth-sensing and motion-tracking technologies.");

                ImGui::Text("librealsense is an open-source cross-platform SDK for working with RealSense devices.");

                ImGui::Text("Full source code is available at"); ImGui::SameLine();
                auto github_pos = ImGui::GetCursorPos();
                ImGui::Text("github.com/realsenseai/librealsense.");

                ImGui::Text("This software is distributed under the"); ImGui::SameLine();
                auto license_pos = ImGui::GetCursorPos();
                ImGui::Text("Apache License, Version 2.0.");

                ImGui::Text("Copyright RealSense Inc 2018-2025.");

                if( RS2_API_BUILD_VERSION )
                {
                    ImGui::Text( "---" );
                    ImGui::Text( "Full version: " );
                    ImGui::SameLine();
                    ImGui::Text( RS2_API_FULL_VERSION_STR );
                }

                ImGui::PushStyleColor(ImGuiCol_Button, sensor_bg);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, sensor_bg);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, sensor_bg);
                ImGui::PushStyleColor(ImGuiCol_Text, light_blue);

                ImGui::SetCursorPos({ realsense_pos.x - 4, realsense_pos.y - 3 });

                hyperlink(window, "RealSense", "https://realsenseai.com/");

                ImGui::SetCursorPos({ github_pos.x - 4, github_pos.y - 3 });
                hyperlink(window, "github.com/realsenseai/librealsense", "https://github.com/realsenseai/librealsense/");

                ImGui::SetCursorPos({ license_pos.x - 4, license_pos.y - 3 });

                hyperlink(window, "Apache License, Version 2.0", "https://raw.githubusercontent.com/realsenseai/librealsense/master/LICENSE");

                ImGui::PopStyleColor(4);


                ImGui::SetCursorScreenPos({ (float)(x0 + w / 2 - 60), (float)(y0 + h - 30) });
                if (ImGui::Button("OK", ImVec2(120, 0))) ImGui::CloseCurrentPopup();

                ImGui::EndPopup();
            }

            ImGui::PopStyleColor(3);
            ImGui::PopStyleVar(2);
        }

        ImGui::PopStyleVar();
        ImGui::PopStyleColor(7);

        ImGui::GetWindowDrawList()->AddLine({ pos1.x, pos1.y + 10 }, { pos1.x,pos1.y + panel_y - 10 }, ImColor(light_grey));


        ImGui::SameLine();
        ImGui::SetCursorPosX(window.width() - panel_width - panel_y);

        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, almost_white_bg);
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, light_blue);
        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, white);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 5));

        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
        ImGui::PopFont();

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    void viewer_model::handle_panel_resize( ux_window & window )
    {
        // The grab strip runs down the pane's right edge, just past its scrollbar so it doesn't steal the scrollbar.
        // ImGui's mouse is in the same units as the layout (ux_window's cursor is in pixels on HiDPI screens).
        const float grab_width = 5.f;
        const float strip_x = panel_width + panel_scrollbar_overhang;
        const ImGuiIO & io = ImGui::GetIO();
        const bool down = io.MouseDown[0];
        const bool over = io.MousePos.x >= strip_x && io.MousePos.x < strip_x + grab_width && io.MousePos.y >= panel_y
                       && ! ImGui::IsPopupOpen( "", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel );

        if( down && ! _panel_prev_mouse_down && over )
        {
            _panel_resizing = true;
            _panel_grab_offset = io.MousePos.x - panel_width;
        }
        _panel_prev_mouse_down = down;

        if( _panel_resizing )
        {
            if( down )
                _panel_width_pref = io.MousePos.x - _panel_grab_offset;
            else
            {
                // The choice is the width seen on release, not a drag past the limits
                _panel_resizing = false;
                _panel_width_pref = panel_width;
                config_file::instance().set( configurations::viewer::panel_width, panel_width );
            }
        }

        // Re-clamped every frame, so shrinking the window narrows the pane and growing it back restores the choice
        // A local copy: std::min/max take references, and a static constexpr member then needs a definition in C++14
        const float min_width = default_panel_width;
        const float max_width = std::max( min_width, window.width() / 2.f );
        panel_width = std::round( std::min( std::max( _panel_width_pref, min_width ), max_width ) );

        if( over || _panel_resizing )
        {
            window.resize_hovered();
            window.set_hovered_over_input();  // keeps the 3D camera still
            // The stream area reads the button from ux_window (tile reorder, ROI, measurements): hide the drag from it
            if( _panel_resizing )
                window.get_mouse().mouse_down[0] = false;
        }
    }

    void viewer_model::update_3d_camera(
        ux_window& win,
        const rect& viewer_rect, bool force)
    {
        if (_measurements.manipulating()) return;
        if (win.get_hovered_over_input()) return;

        mouse_info& mouse = win.get_mouse();
        auto now = std::chrono::high_resolution_clock::now();
        static auto view_clock = std::chrono::high_resolution_clock::now();
        auto sec_since_update = std::chrono::duration<float, std::milli>(now - view_clock).count() / 1000;
        view_clock = now;

        if (fixed_up)
            up = { 0.f, -1.f, 0.f };

        auto dir = target - pos;
        auto x_axis = cross(dir, up);
        auto step = sec_since_update * 0.3f;

        if (ImGui::GetIO().KeysDown[ImGuiKey_W])
        {
            pos = pos + dir * step;
            target = target + dir * step;
        }
        if (ImGui::GetIO().KeysDown[ImGuiKey_S])
        {
            pos = pos - dir * step;
            target = target - dir * step;
        }
        if (ImGui::GetIO().KeysDown[ImGuiKey_D])
        {
            pos = pos + x_axis * step;
            target = target + x_axis * step;
        }
        if (ImGui::GetIO().KeysDown[ImGuiKey_A])
        {
            pos = pos - x_axis * step;
            target = target - x_axis * step;
        }

        if (viewer_rect.contains(mouse.cursor) || force)
        {
            // Whenever the mouse reaches the end of the window
            // and jump back to the start, it will add to the overflow
            // counter, so by adding the overflow value
            // we essentially emulate an infinite display
            auto cx = mouse.cursor.x + overflow.x;
            auto px = mouse.prev_cursor.x + overflow.x;
            auto cy = mouse.cursor.y + overflow.y;
            auto py = mouse.prev_cursor.y + overflow.y;

            auto dragging = ImGui::GetIO().KeysDown[GLFW_KEY_LEFT_CONTROL];

            // Limit how much user mouse can jump between frames
            // This can work poorly when the app FPS is really terrible (< 10)
            // but overall works resonably well
            const auto MAX_MOUSE_JUMP = 200;
            const auto SCROLL_SLOW_MAX_TIME_MS = 50;
            const auto SCROLL_FAST_MIN_TIME_MS = 500;
            float zoom_per_tick = 0.2f;
            static auto prev_scroll_time = std::chrono::high_resolution_clock::now();
            if (mouse.mouse_wheel != 0)
            {
                auto scroll_time = std::chrono::high_resolution_clock::now();
                auto delta_scroll_time = std::chrono::duration_cast<std::chrono::milliseconds>(scroll_time - prev_scroll_time).count();
                prev_scroll_time = scroll_time;

                // scrolling impact is scaled up / down if the scrolling speed is fast / slow
                if (delta_scroll_time < SCROLL_SLOW_MAX_TIME_MS)
                    zoom_per_tick *= 2.f;
                else if (delta_scroll_time > SCROLL_FAST_MIN_TIME_MS)
                    zoom_per_tick *= 0.5f;
            }


            if (std::abs(cx - px) < MAX_MOUSE_JUMP &&
                std::abs(cy - py) < MAX_MOUSE_JUMP )
                arcball_camera_update(
                (float*)&pos, (float*)&target, (float*)&up, view,
                sec_since_update,
                zoom_per_tick,
                -0.1f, // pan speed
                3.0f, // rotation multiplier
                static_cast<int>(viewer_rect.w), static_cast<int>(viewer_rect.h), // screen (window) size
                static_cast<int>(px), static_cast<int>(cx),
                static_cast<int>(py), static_cast<int>(cy),
                (ImGui::GetIO().MouseDown[2] ||
                 ImGui::GetIO().MouseDown[1] ||
                (ImGui::GetIO().MouseDown[0] && dragging)) ? 1 : 0,
                (ImGui::GetIO().MouseDown[0] && !dragging) ? 1 : 0,
                mouse.mouse_wheel,
                0);

            // If we are pressing mouse button
            // inside the 3D viewport
            // we should remember that we
            // are in the middle of manipulation
            // and adjust when mouse leaves the area
            if (ImGui::GetIO().MouseDown[0] ||
                ImGui::GetIO().MouseDown[1] ||
                ImGui::GetIO().MouseDown[2])
            {
                manipulating = true;
            }
        }

        auto rect = viewer_rect;
        rect.w -= 10;

        // If we started manipulating the camera
        // and left the viewport
        if (manipulating && !rect.contains(mouse.cursor))
        {
            // If mouse is no longer pressed,
            // abort the manipulation
            if (!ImGui::GetIO().MouseDown[0] &&
                !ImGui::GetIO().MouseDown[1] &&
                !ImGui::GetIO().MouseDown[2])
            {
                manipulating = false;
                overflow = float2{ 0.f, 0.f };
            }
            else if( ! is_wayland() )  // Wayland does not allow setting the cursor position
            {
                // Wrap-around the mouse in X direction
                auto startx = (mouse.cursor.x - rect.x);
                if (startx < 0)
                {
                    overflow.x -= rect.w;
                    startx += rect.w;
                }
                if (startx > rect.w)
                {
                    overflow.x += rect.w;
                    startx -= rect.w;
                }
                startx += rect.x;

                // Wrap-around the mouse in Y direction
                auto starty = (mouse.cursor.y - rect.y);
                if (starty < 0)
                {
                    overflow.y -= rect.h;
                    starty += rect.h;
                }
                if (starty > rect.h)
                {
                    overflow.y += rect.h;
                    starty -= rect.h;
                }
                starty += rect.y;

                // Set new cursor position
                glfwSetCursorPos(win, startx, starty);
            }
        }
        else overflow = float2{ 0.f, 0.f };

        mouse.prev_cursor = mouse.cursor;
    }

    // Only Alternating Passive Depth interleaves the two exposure classes on one profile. Full Passive
    // delivers passive frames alone, so they stay on the stream's own tile.
    static bool splits_passive_depth( const std::shared_ptr<subdevice_model>& d, const rs2::stream_profile& p )
    {
        if( p.stream_type() != RS2_STREAM_DEPTH && p.stream_type() != RS2_STREAM_INFRARED )
            return false;
        if( ! d || ! d->s || ! d->s->supports( RS2_OPTION_PASSIVE_DEPTH_MODE ) )
            return false;
        return d->s->get_option( RS2_OPTION_PASSIVE_DEPTH_MODE ) == RS2_PASSIVE_DEPTH_MODE_ALTERNATING;
    }

    void viewer_model::begin_stream(std::shared_ptr<subdevice_model> d, rs2::stream_profile p)
    {
        {
            std::lock_guard< std::mutex > lock( streams_mutex );
            auto & active = streams[p.unique_id()];
            active.begin_stream(d, p, *this);
            {
                std::lock_guard< std::mutex > queue_lock( ppf.frames_queue_mutex );
                ppf.frames_queue.emplace(p.unique_id(), rs2::frame_queue(5));
            }

            if( splits_passive_depth( d, p ) )
            {
                int const passive_key = p.unique_id() + PASSIVE_STREAM_KEY_OFFSET;
                auto & passive = streams[passive_key];
                passive.begin_stream( d, p, *this );
                passive.passive = passive.split = true;
                passive.ui_key = passive_key;
                active.split = true;
                passive_streams[p.unique_id()] = passive_key;
            }
            else
                passive_streams.erase( p.unique_id() );  // a mode change may have left the last run's split behind
        }

        // Starting post processing filter rendering thread
        ppf.start();
    }

    bool viewer_model::is_3d_texture_source(frame f) const
    {
        auto profile = f.get_profile().as<video_stream_profile>();
        auto index = profile.unique_id();
        int mapped_index = -2;
        auto iter = streams_origin.find(index);
        if (iter != streams_origin.end())
            mapped_index = iter->second;

        if (!is_rasterizeable(profile.format()))
            return false;

        if (index == selected_tex_source_uid || mapped_index == selected_tex_source_uid || selected_tex_source_uid == -1)
            return true;
        return false;
    }

    std::shared_ptr<texture_buffer> viewer_model::get_last_texture()
    {
        return last_texture;
    }

    std::vector<frame> rs2::viewer_model::get_frames(frame frame)
    {
        std::vector<rs2::frame> res;

        if (auto set = frame.as<frameset>())
            for (auto&& f : set)
                res.push_back(f);

        else
            res.push_back(frame);

        return res;
    }

    frame viewer_model::get_3d_depth_source(frame f)
    {
        auto frames = get_frames(f);

        for (auto&& f : frames)
        {
            if (is_3d_depth_source(f))
                return f;
        }
        return nullptr;
    }

    frame rs2::viewer_model::get_3d_texture_source(frame f)
    {
        auto frames = get_frames(f);

        for (auto&& f : frames)
        {
            if (is_3d_texture_source(f))
                return f;
        }
        return nullptr;
    }

    bool viewer_model::is_3d_depth_source(frame f)
    {
        // While the stream is split the point cloud follows the active class; Full Passive is not split,
        // so its passive frames still feed the 3D view.
        if( is_split_passive_frame( f ) )
            return false;

        auto index = f.get_profile().unique_id();
        int mapped_index = -2;  // matches no source uid; operator[] would insert 0, a real uid
        {
            std::lock_guard< std::mutex > lock( streams_mutex );
            auto it = streams_origin.find( index );
            if( it != streams_origin.end() )
                mapped_index = it->second;
        }

        if(index == selected_depth_source_uid || mapped_index  == selected_depth_source_uid
                ||(selected_depth_source_uid == -1 && f.get_profile().stream_type() == RS2_STREAM_DEPTH))
            return true;
        return false;
    }

    std::shared_ptr<texture_buffer> viewer_model::upload_frame(frame&& f)
    {
        if (f.get_profile().stream_type() == RS2_STREAM_DEPTH)
            ppf.depth_stream_active = true;

        auto index = f.get_profile().unique_id();

        std::lock_guard<std::mutex> lock(streams_mutex);
        auto stream_origin_iter = streams_origin.find(index);
        if( stream_origin_iter == streams_origin.end() || streams.find( stream_origin_iter->second ) == streams.end() )
            return nullptr;

        int key = stream_origin_iter->second;
        auto passive_iter = passive_streams.find( key );
        if( passive_iter != passive_streams.end() && streams.count( passive_iter->second ) && is_passive_frame( f ) )
            key = passive_iter->second;

        return streams[key].upload_frame(std::move(f));
    }

    // Depth and IR frames report the emitter state they were captured with; laser off is a passive frame.
    bool viewer_model::is_passive_frame(const rs2::frame& f) const
    {
        return f.supports_frame_metadata( RS2_FRAME_METADATA_FRAME_EMITTER_MODE )
            && f.get_frame_metadata( RS2_FRAME_METADATA_FRAME_EMITTER_MODE ) == RS2_EMITTER_MODE_OFF;
    }

    // A split stream delivers both exposure classes on one profile, and several frames can arrive in one
    // UI iteration. Keying the passive class apart keeps the latest of each, so neither tile starves.
    int viewer_model::last_frames_key( const rs2::frame & f )
    {
        auto profile_id = f.get_profile().unique_id();
        return is_split_passive_frame( f ) ? profile_id + PASSIVE_STREAM_KEY_OFFSET : profile_id;
    }

    // A laser-off frame of a stream that Alternating Passive Depth splits into two tiles. Reached from the UI,
    // frame callback and post-processing threads, so the lookup needs the lock begin_stream writes under.
    bool viewer_model::is_split_passive_frame( const rs2::frame & f )
    {
        auto index = f.get_profile().unique_id();
        {
            std::lock_guard< std::mutex > lock( streams_mutex );
            auto origin = streams_origin.find( index );
            if( ! passive_streams.count( index )
                && ( origin == streams_origin.end() || ! passive_streams.count( origin->second ) ) )
                return false;
        }
        return is_passive_frame( f );
    }

    std::shared_ptr< subdevice_model > viewer_model::get_frame_subdevice( rs2::frame const & frame ) const
    {
        auto uid = frame.get_profile().unique_id();
        auto it = streams.find( uid );
        if( it == streams.end() )
        {
            auto orig = streams_origin.find( uid );
            if( orig != streams_origin.end() )
                it = streams.find( orig->second );
        }
        return it != streams.end() ? it->second.dev : nullptr;
    }

    // Object detection runs on a single color imager of its own camera: dual-RGB firmware reports boxes for
    // the lower-indexed color stream, and a device with one color sensor only has index 0. Taken from the
    // supported profiles, not the active streams, so Color 2 streaming alone never gets the overlay.
    int viewer_model::od_color_stream_index( device_model const * dev_model ) const
    {
        int index = std::numeric_limits< int >::max();
        if( ! dev_model )
            return index;
        for( auto const & sub : dev_model->subdevices )
            for( auto const & p : sub->profiles )
                if( p.stream_type() == RS2_STREAM_COLOR )
                    index = std::min( index, p.stream_index() );
        return index;
    }

    rs2::rect viewer_model::project_color_bbox_to_depth( const rs2::rect &     color_bbox,
                                                         const uint16_t *      depth_data,
                                                         float                 depth_scale,
                                                         const rs2_intrinsics & depth_intrin,
                                                         const rs2_intrinsics & color_intrin,
                                                         const rs2_extrinsics & color_to_depth,
                                                         const rs2_extrinsics & depth_to_color,
                                                         const rs2::rect &     depth_frame_rect )
    {
        // Project both corners of the color bbox into depth-frame coordinates
        float src_tl[2] = { color_bbox.x, color_bbox.y };
        float src_br[2] = { color_bbox.x + color_bbox.w, color_bbox.y + color_bbox.h };
        float dst_tl[2], dst_br[2];
        rs2_project_color_pixel_to_depth_pixel( dst_tl, depth_data, depth_scale, 0.1f, 10.f,
                                                &depth_intrin, &color_intrin, &color_to_depth, &depth_to_color, src_tl );
        rs2_project_color_pixel_to_depth_pixel( dst_br, depth_data, depth_scale, 0.1f, 10.f,
                                                &depth_intrin, &color_intrin, &color_to_depth, &depth_to_color, src_br );
        return rs2::rect{ dst_tl[0], dst_tl[1], dst_br[0] - dst_tl[0], dst_br[1] - dst_tl[1] }.intersection( depth_frame_rect );
    }

    // Group the tick's frames per camera and hand each camera's set to update_device_detections. The OD stream
    // and the color stream it describes sit on different sensors of the same device, so with several cameras
    // connected an OD frame must never be paired against another camera's color or depth.
    void viewer_model::process_object_detection_frames( std::map< int, rs2::frame > & last_frames )
    {
        // These frame types have no default constructor; initialise from an empty rs2::frame.
        struct device_frames
        {
            rs2::object_detection_frame odf{ rs2::frame{} };
            rs2::video_frame cf{ rs2::frame{} };
            rs2::depth_frame df{ rs2::frame{} };
            std::shared_ptr< subdevice_model > color_sub;
            bool fresh_depth = false;
        };
        std::map< device_model *, device_frames > per_device;
        auto const now = std::chrono::high_resolution_clock::now();

        // Seed an entry per camera that shows a color stream, so a camera that stopped delivering frames
        // (sensor stopped, cable pulled) still ages its overlay out instead of leaving it frozen on screen.
        for( auto const & s : streams )
        {
            auto const & sm = s.second;
            if( ! sm.dev || ! sm.dev->dev_model )
                continue;
            auto const stype = sm.profile.stream_type();
            bool const is_od_color = stype == RS2_STREAM_COLOR
                && sm.profile.stream_index() == od_color_stream_index( sm.dev->dev_model );
            if( ! is_od_color && stype != RS2_STREAM_DEPTH )
                continue;
            auto & frames = per_device[sm.dev->dev_model];
            if( is_od_color )
                frames.color_sub = sm.dev;
            // Reuse the displayed frame cache: USB sensors need not arrive in the same render tick.
            // Stopped/stalled streams must not supply stale inputs to a later OD session.
            auto const fps = sm.profile.fps();
            if( ! sm.dev->streaming || ! sm.texture || fps <= 0
                || now - sm.last_frame > std::chrono::duration< double >( 3. / fps ) )
                continue;
            auto cached = sm.texture->get_last_frame();
            if( is_od_color )
                frames.cf = cached.as< rs2::video_frame >();
            else if( ! frames.df )
                frames.df = cached.as< rs2::depth_frame >();
        }

        for( auto & kv : last_frames )
        {
            rs2::frame & frame = kv.second;
            if( ! frame )
                continue;

            auto stype = frame.get_profile().stream_type();
            if( stype != RS2_STREAM_OBJECT_DETECTION && stype != RS2_STREAM_COLOR && stype != RS2_STREAM_DEPTH )
                continue;

            auto sub = get_frame_subdevice( frame );
            if( ! sub || ! sub->dev_model )
                continue;
            auto & frames = per_device[sub->dev_model];

            if( stype == RS2_STREAM_OBJECT_DETECTION )
            {
                if( ! frames.odf )
                    frames.odf = frame.as< rs2::object_detection_frame >();
            }
            else if( stype == RS2_STREAM_COLOR )
            {
                // Same rule the draw gate uses, so the two always agree on which stream carries the overlay
                if( frame.get_profile().stream_index() == od_color_stream_index( sub->dev_model ) )
                    frames.cf = frame.as< rs2::video_frame >();
            }
            else if( ! frames.fresh_depth )
            {
                frames.df = frame.as< rs2::depth_frame >();
                frames.fresh_depth = true;
            }
        }

        for( auto & kv : per_device )
        {
            auto & frames = kv.second;
            // Without a color stream on this camera we have nowhere to draw
            if( frames.color_sub && frames.color_sub->detected_objects )
                update_device_detections( frames.odf, frames.cf, frames.df, frames.color_sub->detected_objects );
        }
    }

    // Turn one camera's object detection frame into the overlay entries drawn on its color stream.
    void viewer_model::update_device_detections( rs2::object_detection_frame const & odf,
                                                 rs2::video_frame const & cf,
                                                 rs2::depth_frame const & df,
                                                 std::shared_ptr< atomic_objects_in_frame > const & objects )
    {
        // A render tick without new OD is normal. Expire by elapsed time, not display refresh rate.
        // Color may come from its recent displayed-frame cache; Depth is optional.
        auto const now = std::chrono::steady_clock::now();
        static constexpr auto OD_TIMEOUT = std::chrono::milliseconds( 200 );
        if( ! odf || ! cf )
        {
            if( ! cf || now - objects->last_od_frame_time > OD_TIMEOUT )
            {
                std::lock_guard< std::mutex > lock( objects->mutex );
                objects->clear();
            }
            return;
        }
        objects->last_od_frame_time = now;

        // Fresh OD frame with no detections — clear
        if( odf.get_detection_count() == 0 )
        {
            std::lock_guard< std::mutex > lock( objects->mutex );
            objects->clear();
            return;
        }

        try
        {
            auto color_vsp = cf.get_profile().as< rs2::video_stream_profile >();
            rs2_intrinsics color_intrin = color_vsp.get_intrinsics();
            rs2::rect color_frame_rect{ 0.f, 0.f, float( color_intrin.width ), float( color_intrin.height ) };

            // Depth is optional: only the application distance estimate below needs it
            rs2_intrinsics depth_intrin{};
            rs2_extrinsics color_to_depth{}, depth_to_color{};
            uint16_t const * depth_data = nullptr;
            if( df )
            {
                auto depth_vsp = df.get_profile().as< rs2::video_stream_profile >();
                depth_intrin = depth_vsp.get_intrinsics();
                color_to_depth = color_vsp.get_extrinsics_to( depth_vsp );
                depth_to_color = depth_vsp.get_extrinsics_to( color_vsp );
                depth_data = reinterpret_cast< uint16_t const * >( df.get_data() );
            }
            rs2::rect depth_frame_rect{ 0.f, 0.f, float( depth_intrin.width ), float( depth_intrin.height ) };

            com::depth_image_16 com_raw{ depth_data, depth_intrin.width, depth_intrin.height };
            std::vector< uint8_t > depth8u_buf( depth_intrin.width * depth_intrin.height );
            com::depth_image_8 com_depth8u{ depth8u_buf.data(), depth_intrin.width, depth_intrin.height };
            bool depth8u_ready = false;

            objects_in_frame new_objects;
            unsigned int const count = odf.get_detection_count();
            auto const distance_source = objects->distance_source;

            // Non-maximum suppression: sort by score, suppress overlapping same-class boxes
            static constexpr float NMS_IOU_THRESHOLD   = 0.55f;
            static constexpr int   NMS_SCORE_THRESHOLD = 45;
            std::vector< rs2_object_detection > raw_dets( count );
            for( unsigned int i = 0; i < count; ++i )
                raw_dets[i] = odf.get_detection( i );
            std::sort( raw_dets.begin(), raw_dets.end(),
                []( const rs2_object_detection & a, const rs2_object_detection & b ) { return a.score > b.score; } );
            std::vector< bool > suppressed( count, false );
            for( size_t i = 0; i < count; ++i )
                if( raw_dets[i].score < NMS_SCORE_THRESHOLD )
                    suppressed[i] = true;
            for( size_t i = 0; i < count; ++i )
            {
                if( suppressed[i] ) continue;
                rs2::rect bi{ float( raw_dets[i].top_left_x ), float( raw_dets[i].top_left_y ),
                              float( raw_dets[i].bottom_right_x - raw_dets[i].top_left_x ),
                              float( raw_dets[i].bottom_right_y - raw_dets[i].top_left_y ) };
                for( size_t j = i + 1; j < count; ++j )
                {
                    if( suppressed[j] || raw_dets[j].class_id != raw_dets[i].class_id ) continue;
                    rs2::rect bj{ float( raw_dets[j].top_left_x ), float( raw_dets[j].top_left_y ),
                                  float( raw_dets[j].bottom_right_x - raw_dets[j].top_left_x ),
                                  float( raw_dets[j].bottom_right_y - raw_dets[j].top_left_y ) };
                    float inter_area = bi.intersection( bj ).area();
                    float union_area = bi.area() + bj.area() - inter_area;
                    if( union_area > 0.f && inter_area / union_area > NMS_IOU_THRESHOLD )
                        suppressed[j] = true;
                }
            }

            size_t obj_id = 0;
            for( size_t i = 0; i < count; ++i )
            {
                if( suppressed[i] ) continue;
                rs2_object_detection const & det = raw_dets[i];

                // Pixel-coordinate bounding box in the color frame
                rs2::rect color_bbox{ float( det.top_left_x ),
                                      float( det.top_left_y ),
                                      float( det.bottom_right_x - det.top_left_x ),
                                      float( det.bottom_right_y - det.top_left_y ) };
                rs2::rect normalized_color_bbox = color_bbox.normalize( color_frame_rect );

                float const hkr_depth_m = det.depth;
                float viewer_depth_m = 0.f;
                bool  minz_violation = false;  // true only if a check below actively fires

                // TODO: temporary — runs unconditionally (not just when the Detection Distance
                // combo needs it) so the minZ checks below have host data to check; revert once
                // HKR COM is reliable.
                if( df )
                {
                    if( !depth8u_ready )
                    {
                        com::center_of_mass_calculator::create_depth_8u( com_raw, com_depth8u );
                        depth8u_ready = true;
                    }
                    // COM ROI: scale the color bbox to depth resolution, clipped to the frame.
                    float const depth_scale_x = float( depth_intrin.width  ) / float( color_intrin.width  );
                    float const depth_scale_y = float( depth_intrin.height ) / float( color_intrin.height );
                    rs2::rect depth_bbox = rs2::rect{
                        color_bbox.x * depth_scale_x, color_bbox.y * depth_scale_y,
                        color_bbox.w * depth_scale_x, color_bbox.h * depth_scale_y }.intersection( depth_frame_rect );
                    int const com_x = (int)depth_bbox.x;
                    int const com_y = (int)depth_bbox.y;
                    com::rect  com_bbox{ com_x, com_y,
                                         (int)( depth_bbox.x + depth_bbox.w + 0.5f ) - com_x,
                                         (int)( depth_bbox.y + depth_bbox.h + 0.5f ) - com_y };
                    com::vec2f com_center{ depth_bbox.x + depth_bbox.w * 0.5f,
                                           depth_bbox.y + depth_bbox.h * 0.5f };
                    com::camera_intrinsics com_intrin{ depth_intrin.fx, depth_intrin.fy,
                                                       depth_intrin.ppx, depth_intrin.ppy };
                    // Project bbox center from color space to raw-depth space to get
                    // the stereo-baseline pixel shift; keep {0,0} if no depth at bbox center.
                    float shift_x = 0.f, shift_y = 0.f;
                    float center_px[2] = { color_bbox.x + color_bbox.w * 0.5f,
                                           color_bbox.y + color_bbox.h * 0.5f };
                    float const depth_units = df.get_units();
                    float depth_px[2]  = { -1.f, -1.f };
                    rs2_project_color_pixel_to_depth_pixel( depth_px, depth_data, depth_units, 0.1f, 10.f,
                        &depth_intrin, &color_intrin, &color_to_depth, &depth_to_color, center_px );
                    if( depth_px[0] >= 0.f && depth_px[0] < float( depth_intrin.width ) &&
                        depth_px[1] >= 0.f && depth_px[1] < float( depth_intrin.height ) )
                    {
                        uint16_t center_raw = depth_data[(int)depth_px[1] * depth_intrin.width + (int)depth_px[0]];
                        float const center_m = center_raw * depth_units;
                        if( center_m > 0.4f && center_m < 8.0f )
                        {
                            shift_x = depth_px[0] - center_px[0] * depth_scale_x;
                            shift_y = depth_px[1] - center_px[1] * depth_scale_y;
                        }
                    }
                    com::person_center_of_mass com_result{};
                    com::center_of_mass_calculator::calculate( com_raw, com_depth8u, com_bbox, com_center,
                                                               &com_intrin, com_result, { shift_x, shift_y } );
                    if( com_result.mean_body_depth > 0.f )
                        viewer_depth_m = com_result.mean_body_depth / 1000.f;

                    // Below minZ, calculate() can lock onto a background object instead of the
                    // subject; is_minz_violation() is not FW-mirrored — kept as a reference for FW.
                    if( com::center_of_mass_calculator::is_minz_violation(
                            com_raw, com_bbox, com_intrin, com_result.mean_body_depth,
                            com_result.is_primary ) )
                    {
                        viewer_depth_m = 0.f;
                        minz_violation = true;
                    }
                }

                // TODO: temporary minZ workaround — overrides the picked distance here since FW
                // reports a confidently-wrong depth instead of 0 below minZ. Remove once FW fixes minZ.
                float const mean_depth
                    = minz_violation ? 0.f : pick_detection_distance( distance_source, hkr_depth_m, viewer_depth_m );

                // No class label on the boxes: an uploaded model keeps the built-in class ids, so the built-in
                // names (Person) would be wrong for it, and a one-class model needs no label
                new_objects.emplace_back( obj_id++, std::string(), normalized_color_bbox, mean_depth,
                                          hkr_depth_m, det.score,
                                          static_cast< object_type >( det.class_id ) );
            }

            std::lock_guard< std::mutex > lock( objects->mutex );
            if( objects->sensor_is_on )
                objects->swap( new_objects );
            else
                objects->clear();
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Object detection processing: " << e.what() );
        }
    }


    void viewer_model::draw_viewport(const rect& viewer_rect,
        ux_window& window, int devices, std::string& error_message,
        std::shared_ptr<texture_buffer> texture, points points, labeled_points labeled_points)
    {
        if (!modal_notification_on)
            updates->draw(not_model, window, error_message);

        static bool first = true;
        if (first)
        {
            update_3d_camera(window, viewer_rect, true);
            first = false;
        }

        if (!is_3d_view)
        {
            render_2d_view(viewer_rect, window,
                static_cast<int>(get_output_height()), window.get_font(), window.get_large_font(),
                devices, window.get_mouse(), error_message);
        }
        else
        {
            if (paused)
                show_paused_icon(window.get_large_font(), static_cast<int>(panel_width + 15), static_cast<int>(panel_y + 15 + 60), 0);

            show_3dviewer_header(window, viewer_rect, paused, error_message);

            update_3d_camera(window, viewer_rect);

            _measurements.update_input(window, viewer_rect);

            rect window_size{ 0, 0, (float)window.width(), (float)window.height() };
            rect fb_size{ 0, 0, (float)window.framebuf_width(), (float)window.framebuf_height() };
            rect new_rect = viewer_rect.normalize(window_size).unnormalize(fb_size);

            render_3d_view(new_rect, window, texture, points, labeled_points);

            // Below the 3D header
            if( auto pose_stream = get_visible_pose_stream() )
                if( auto pose = pose_stream->texture->get_last_frame().as< pose_frame >() )
                    pose_stream->show_pose_values( { viewer_rect.x, viewer_rect.y + 60 }, pose.get_pose_data() );

            auto rect_copy = viewer_rect;
            rect_copy.y += 60;
            rect_copy.h -= 60;

            if (rect_copy.contains(window.get_mouse().cursor))
                _measurements.show_tooltip(window);
        }

        // Space also activates the focused widget (combo, checkbox, button); only pause when it didn't
        if (ImGui::IsKeyPressed(ImGuiKey_Space) && !GImGui->NavActivateId && !ImGui::GetActiveID())
        {
            if (paused)
            {
                for (auto&& s : streams)
                {
                    if (s.second.dev)
                    {
                        s.second.dev->resume();
                        if (auto p = s.second.dev->dev.as<playback>())
                        {
                            p.resume();
                        }
                    }
                }
            }
            else
            {
                for (auto&& s : streams)
                {
                    if (s.second.dev)
                    {
                        s.second.dev->pause();
                        if (s.second.dev->dev.is<playback>())
                        {
                            auto p = s.second.dev->dev.as<playback>();
                            p.pause();
                        }
                    }
                }
            }
            paused = !paused;
        }
    }

    std::map<int, rect> viewer_model::get_interpolated_layout(const std::map<int, rect>& l)
    {
        using namespace std::chrono;
        auto now = high_resolution_clock::now();
        if (l != _layout) // detect layout change
        {
            _transition_start_time = now;
            _old_layout = _layout;
            _layout = l;
        }

        //if (_old_layout.size() == 0 && l.size() == 1) return l;

        auto diff = now - _transition_start_time;
        auto ms = duration_cast<milliseconds>(diff).count();
        auto t = smoothstep(static_cast<float>(ms), 0, 100);

        std::map<int, rect> results;
        for (auto&& kvp : l)
        {
            auto stream = kvp.first;
            if (_old_layout.find(stream) == _old_layout.end())
            {
                _old_layout[stream] = _layout[stream].center();
            }
            results[stream] = lerp( _old_layout[stream], t, _layout[stream] );
        }

        return results;
    }

    size_t viewer_model::init_depth_uid()
    {
        size_t count = 0;

        for (auto&& s : streams)
        {
            if (s.second.is_stream_visible() && ! s.second.passive &&
                s.second.profile.stream_type() == RS2_STREAM_DEPTH)
            {
                auto stream_origin_iter = streams_origin.find(s.second.profile.unique_id());
                if (selected_depth_source_uid == -1)
                {
                    if (stream_origin_iter != streams_origin.end() &&
                        streams.find(stream_origin_iter->second) != streams.end())
                    {
                        selected_depth_source_uid = stream_origin_iter->second;
                    }
                }
                ++count;
            }
        }
        return count;
    }

    void viewer_model::init_labeled_points_uid()
    {
        for (auto&& s : streams)
        {
            if (s.second.is_stream_visible() &&
                s.second.profile.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
            {
                auto stream_origin_iter = streams_origin.find(s.second.profile.unique_id());
                if (stream_origin_iter != streams_origin.end() &&
                    streams.find(stream_origin_iter->second) != streams.end() &&
                    selected_labeled_points_source_uid != stream_origin_iter->second)
                {
                    selected_labeled_points_source_uid = stream_origin_iter->second;
                }
            }
        }
    }

    void viewer_model::draw_zone_3d(Zone zone, const rs2::labeled_points& frame)
    {
        const auto MM_TO_METER_SCALE = 0.001f; // coords are in mm, converts to meters
        auto zone_to_draw = init_zone(zone, frame, MM_TO_METER_SCALE);
        // Nothing to draw, and nothing opened: an exception between glBegin and glEnd would
        // leave the GL state machine mid-primitive and fail every later call.
        if( zone_to_draw.empty() )
            return;

        glLineWidth(4.0f);
        glBegin(GL_LINE_LOOP);
        set_polygon_color(zone);

        for (vertex& v : zone_to_draw)
        {
            // we transform LPC to depth - z=0 in LPC will be transformed to depth sensor (=camera) height
            // - drawn after the matrix rotation & translation
            glVertex3f(v.x, v.y, 0); 
        }

        glEnd();
        glLineWidth(1.0f);
    }

    void viewer_model::draw_label_legend(float x, float y, bool right, bool bottom, rs2_stream stream, int classes)
    {
        typedef std::vector< std::pair< std::string, float3 > > legend;
        static const legend lpcl_entries = []()
        {
            auto colors = labeled_point_cloud_utilities::get_label_to_color3f();
            return legend{ { "Ground", colors[RS2_POINT_CLOUD_LABEL_GROUND] },
                           { "Obstacle", colors[RS2_POINT_CLOUD_LABEL_OBSTACLE] },
                           { "Overhead", colors[RS2_POINT_CLOUD_LABEL_OVERHEAD] },
                           { "Unknown / invalid", colors[RS2_POINT_CLOUD_LABEL_UNKNOWN] } };
        }();
        static const legend mask_entries = []()
        {
            legend res;
            for( int l = RS2_SEGMENTATION_LABEL_FLOOR; l < RS2_SEGMENTATION_LABEL_COUNT; ++l )
                res.emplace_back( rs2_segmentation_label_to_string( rs2_segmentation_label( l ) ),
                                  labeled_point_cloud_utilities::get_segmentation_label_color3f( uint8_t( l ) ) );
            return res;
        }();
        legend enabled;
        for( size_t i = 0; i < mask_entries.size(); ++i )  // label i + 1 is class flag bit i
            if( classes & ( 1 << i ) )
                enabled.push_back( mask_entries[i] );
        auto const & entries = stream == RS2_STREAM_SEGMENTATION ? enabled : lpcl_entries;
        if( entries.empty() )
            return;

        const float font = ImGui::GetFontSize();
        const float pad = 6.f, swatch = font * 0.8f, gap = 6.f, line = font + 3.f;
        float text_w = 0.f;
        for (auto& e : entries)
            text_w = std::max(text_w, ImGui::CalcTextSize(e.first.c_str()).x);
        const float w = pad * 2 + swatch + gap + text_w;
        const float h = pad * 2 + line * entries.size() - 3.f;
        const float x0 = right ? x - w : x;
        const float y0 = bottom ? y - h : y;

        auto dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled({ x0, y0 }, { x0 + w, y0 + h }, ImColor(0.f, 0.f, 0.f, 0.6f), 3.f);
        float ly = y0 + pad;
        for (auto& e : entries)
        {
            const float3 & col = e.second;
            const float sy = ly + (font - swatch) / 2;
            dl->AddRectFilled({ x0 + pad, sy }, { x0 + pad + swatch, sy + swatch }, ImColor(col.x, col.y, col.z));
            dl->AddText({ x0 + pad + swatch + gap, ly }, ImColor(1.f, 1.f, 1.f), e.first.c_str());
            ly += line;
        }
    }

    // Safety zones of the labeled point cloud, in its mapping frame; the points themselves are drawn by the
    // point-cloud renderer (render_hkr_cloud)
    void viewer_model::draw_3d_labeled_points(const rect& viewer_rect, rs2::labeled_points labeled_points)
    {
        if (!show_safety_zones_3d)
            return;

        auto labeled_points_profile = last_labeled_points.get_profile().as<video_stream_profile>();
        auto& lpc_stream_model = streams.at(labeled_points_profile.unique_id());

        rs2_extrinsics lpc_to_depth = lpc_stream_model.dev->get_extrinsics_from_depth();
        auto rot = lpc_to_depth.rotation;
        GLfloat rotation_matrix[16] = { rot[0], rot[3], rot[6], 0,
                                        rot[1], rot[4], rot[7], 0,
                                        rot[2], rot[5], rot[8], 0,
                                         0    ,   0,      0,    1 };
        glMultMatrixf(rotation_matrix);

        // getting inverse of the translation, in depth coordinates, as this is the one needed by OpenGL
        glTranslatef(-lpc_to_depth.translation[0], -lpc_to_depth.translation[1], -lpc_to_depth.translation[2]);

        draw_zone_3d(Zone::Danger, labeled_points);
        draw_zone_3d(Zone::Warning, labeled_points);
        draw_zone_3d(Zone::Diagnostic, labeled_points);

        glColor4f(1.f, 1.f, 1.f, 1.f);

        check_gl_error();
    }

    // Wrap the device cloud's Z (organized W x H, depth frame) in a Z16 depth frame with 1 mm units and
    // colorize it with the settings of the depth colorizer that textures the host cloud.
    rs2::frame viewer_model::colorize_device_points( int width, int height )
    {
        const float depth_units = 0.001f;
        if( ! _device_pc_sw_device || _device_pc_sw_profile.as< video_stream_profile >().width() != width
            || _device_pc_sw_profile.as< video_stream_profile >().height() != height )
        {
            _device_pc_sw_device = std::make_shared< rs2::software_device >();
            _device_pc_sw_sensor = std::make_shared< rs2::software_sensor >(
                _device_pc_sw_device->add_sensor( "Device point cloud depth" ) );
            rs2_intrinsics intrinsics{};
            intrinsics.width = width;
            intrinsics.height = height;
            _device_pc_sw_profile = _device_pc_sw_sensor->add_video_stream(
                { RS2_STREAM_DEPTH, 0, 0, width, height, 30, 2, RS2_FORMAT_Z16, intrinsics } );
            _device_pc_sw_queue = std::make_shared< rs2::frame_queue >( 1 );
            _device_pc_sw_sensor->open( _device_pc_sw_profile );
            _device_pc_sw_sensor->start( *_device_pc_sw_queue );
        }

        // Settings of the depth stream that textures the host cloud, else of the device cloud's own stream
        std::shared_ptr< rs2::colorizer > source;
        auto depth_it = streams.find( selected_depth_source_uid );
        if( depth_it != streams.end() && depth_it->second.texture && depth_it->second.texture->colorize )
            source = depth_it->second.texture->colorize;
        auto pc_it = streams.find( last_device_points.get_profile().unique_id() );
        if( ! source && pc_it != streams.end() && pc_it->second.texture && pc_it->second.texture->colorize )
            source = pc_it->second.texture->colorize;
        if( ! _device_pc_colorizer )
            _device_pc_colorizer = std::make_shared< rs2::colorizer >();
        if( source )
            copy_colorizer_options( *source, *_device_pc_colorizer );

        _device_pc_sw_sensor->on_video_frame( { (void *)_device_pc_z16.data(),
                                                []( void * ) {},
                                                width * 2,
                                                2,
                                                last_device_points.get_timestamp(),
                                                RS2_TIMESTAMP_DOMAIN_SYSTEM_TIME,
                                                static_cast< int >( last_device_points.get_frame_number() ),
                                                _device_pc_sw_profile,
                                                depth_units } );
        rs2::frame depth;
        if( ! _device_pc_sw_queue->try_wait_for_frame( &depth, 100 ) )
            return {};
        return _device_pc_colorizer->colorize( depth );
    }

    // A device cloud's points, rs2::points or rs2::colored_points: x of the first point (y, z follow), the floats from
    // one point to the next, and the point count; nullptr when the frame is neither
    static const float * device_cloud_xyz( const rs2::frame & cloud, size_t & step, size_t & count )
    {
        step = count = 0;
        if( auto colored = cloud.as< rs2::colored_points >() )
        {
            step = sizeof( rs2::colored_vertex ) / sizeof( float );
            count = colored.size();
            return &colored.get_colored_vertices()->x;
        }
        auto points = cloud.as< rs2::points >();
        if( ! points )
            return nullptr;
        step = sizeof( rs2::vertex ) / sizeof( float );
        count = points.size();
        return &points.get_vertices()->x;
    }

    // A new device point-cloud frame: keep it and colorize it once, for both the 3D view and the 2D tile
    void viewer_model::update_device_points( rs2::frame pc )
    {
        last_device_points = pc;
        _device_pc_colors = rs2::frame();

        auto profile = pc.get_profile().as< video_stream_profile >();
        if( ! profile || profile.width() <= 0 )
            return;
        const int width = profile.width(), height = profile.height();

        const float * xyz = nullptr;
        size_t step = 0, count = 0;
        try
        {
            xyz = device_cloud_xyz( pc, step, count );
        }
        catch( const std::exception & e )
        {
            LOG_ERROR( "Failed to read device point cloud data: " << e.what() );
            return;
        }
        if( ! xyz || count != size_t( width ) * height )
            return;  // not organized: no image to colorize

        _device_pc_z16.assign( count, 0 );
        for( size_t i = 0; i < count; ++i, xyz += step )
        {
            if( xyz[2] > 0.f && std::isfinite( xyz[0] ) && std::isfinite( xyz[1] ) && std::isfinite( xyz[2] ) )
                _device_pc_z16[i] = static_cast< uint16_t >( std::min( xyz[2] * 1000.f + .5f, 65535.f ) );
        }
        try
        {
            _device_pc_colors = colorize_device_points( width, height );
        }
        catch( const std::exception & e )
        {
            LOG_ERROR( "Failed to colorize device point cloud: " << e.what() );
        }

        // XYZRGB: each point's own color, black for points without one (alpha 0); a frame with no color at all keeps the
        // depth colors
        auto colored = pc.as< rs2::colored_points >();
        auto vertices = colored ? colored.get_colored_vertices() : nullptr;
        if( _device_pc_colors && vertices
            && std::any_of( vertices, vertices + count, []( const rs2::colored_vertex & v ) { return v.a != 0; } ) )
        {
            auto rgb = static_cast< uint8_t * >( const_cast< void * >( _device_pc_colors.get_data() ) );
            for( size_t i = 0; i < count; ++i, rgb += 3 )
            {
                const auto & v = vertices[i];
                rgb[0] = v.a ? v.r : 0;
                rgb[1] = v.a ? v.g : 0;
                rgb[2] = v.a ? v.b : 0;
            }
        }
    }

    // Any stream of this type enabled and streaming (or paused) on its sensor
    bool viewer_model::is_streaming(rs2_stream type) const
    {
        for (auto&& kv : streams)
            if (kv.second.profile.stream_type() == type && is_stream_streaming(kv.first))
                return true;
        return false;
    }

    // The stream with this key enabled and streaming (or paused) on its sensor
    bool viewer_model::is_stream_streaming(int key) const
    {
        auto it = streams.find(key);
        if (it == streams.end() || !it->second.dev)
            return false;
        auto& sub = *it->second.dev;
        auto enabled_it = sub.stream_enabled.find(key);
        return sub.is_paused() || (sub.streaming && enabled_it != sub.stream_enabled.end() && enabled_it->second);
    }

    // Image streams such as the occupancy grid: show the 2D view when one starts
    void viewer_model::switch_to_2d_view()
    {
        if (!is_3d_view)
            return;
        is_3d_view = false;
        config_file::instance().set(configurations::viewer::is_3d_view, is_3d_view);
    }

    // Point-cloud streams have no 2D picture of their own: show the 3D view when one starts
    void viewer_model::switch_to_3d_view(ux_window& win, const rect& viewer_rect)
    {
        if (is_3d_view)
            return;
        is_3d_view = true;
        config_file::instance().set(configurations::viewer::is_3d_view, is_3d_view);
        update_3d_camera(win, viewer_rect, true);
    }

    // A point under the cursor, from either point cloud: measurement tool, coordinates tooltip, and track-ball
    void viewer_model::on_point_picked(ux_window& win, const float3& p, const float3& normal)
    {
        _measurements.mouse_pick(win, p, normal);

        // Adjust track-ball controller based on picked position
        // 1. Place target at the closest point to p, along (pos, target) interval
        // 2. When zooming-in, move camera target and position toward p
        if (!win.get_mouse().mouse_down[0])
        {
            auto x1x2 = target - pos;
            auto x1x0 = p - pos;
            auto t = (x1x2 * x1x0) / (x1x2 * x1x2);
            auto p1 = pos + x1x2* t;

            if (t > 0) { // Don't adjust if pointcloud is behind us
                target = lerp(p1, target, 0.9f);

                if (win.get_mouse().mouse_wheel > 0)
                {
                    pos = lerp(p, pos, 0.9f);
                    target = lerp(p, target, 0.9f);
                }
            }
        }
    }

    // Host-style points (W x H vertices, then texture coordinates at each texel center) from _host_points_xyz,
    // so the HKR clouds go through the host point-cloud renderer
    rs2::points viewer_model::make_host_points(rs2::frame source)
    {
        if (!_host_points_maker)
            _host_points_maker = std::make_shared< rs2::filter >( [this]( rs2::frame f, rs2::frame_source & src )
            {
                auto vsp = f.get_profile().as< rs2::video_stream_profile >();
                auto lpc = f.as< rs2::labeled_points >();
                // Safety-camera profiles describe the USB carrier, not the organized cloud.
                const int w = lpc ? lpc.get_width() : vsp.width();
                const int h = lpc ? lpc.get_height() : vsp.height();
                auto it = _host_points_profiles.find( vsp.unique_id() );
                if( it == _host_points_profiles.end()
                    || it->second.as< video_stream_profile >().width() != w
                    || it->second.as< video_stream_profile >().height() != h )
                {
                    // Already-computed XYZ needs only buffer dimensions; projection uses the texture profile.
                    rs2_intrinsics intr = {};
                    intr.width = w;
                    intr.height = h;
                    auto profile = lpc ? vsp.clone( RS2_STREAM_DEPTH, 0, RS2_FORMAT_XYZ32F, w, h, intr )
                                       : vsp.clone( RS2_STREAM_DEPTH, 0, RS2_FORMAT_XYZ32F );
                    _host_points_profiles[vsp.unique_id()] = std::move( profile );
                    it = _host_points_profiles.find( vsp.unique_id() );
                }
                auto out = src.allocate_points( it->second, f ).as< rs2::points >();
                auto v = const_cast< rs2::vertex * >( out.get_vertices() );
                auto t = const_cast< rs2::texture_coordinate * >( out.get_texture_coordinates() );
                const size_t n = std::min( out.size(), _host_points_xyz.size() );
                const bool uv = _host_points_uv.size() == _host_points_xyz.size();
                for( size_t i = 0; i < n; ++i )
                {
                    v[i] = _host_points_xyz[i];
                    t[i] = uv ? _host_points_uv[i]
                              : rs2::texture_coordinate{ ( float( i % w ) + .5f ) / w, ( float( i / w ) + .5f ) / h };
                }
                src.frame_ready( out );
            } );
        return _host_points_maker->process(source).as< rs2::points >();
    }

    // Device point cloud: host-style points (invalid -> 0,0,0), once per frame. Texture: the selected Color / IR
    // stream, each point projected into it as rs2::pointcloud does; else the cloud's colors (_device_pc_colors)
    void viewer_model::prepare_device_cloud()
    {
        rs2::video_frame tex_frame{ rs2::frame() };
        int tex_uid = selected_texture_stream( tex_frame );

        if (last_device_points.get_frame_number() == _device_pc_frame_number
            && last_device_points.get_timestamp() == _device_pc_timestamp && _device_pc_host_points
            && tex_uid == _device_pc_tex_uid)
            return;
        _device_pc_frame_number = last_device_points.get_frame_number();
        _device_pc_timestamp = last_device_points.get_timestamp();
        _device_pc_host_points = points();
        _device_pc_tex_frame = rs2::frame();

        auto profile = last_device_points.get_profile().as<video_stream_profile>();
        auto colors = _device_pc_colors.as<video_frame>();
        size_t step = 0, count = 0;
        auto xyz = device_cloud_xyz( last_device_points, step, count );
        if (!profile || (!colors && tex_uid < 0) || !xyz || count != size_t(profile.width()) * profile.height())
            return;

        _host_points_xyz.resize(count);
        for (size_t i = 0; i < count; ++i, xyz += step)
        {
            const bool valid = xyz[2] > 0.f && std::isfinite(xyz[0]) && std::isfinite(xyz[1]) && std::isfinite(xyz[2]);
            _host_points_xyz[i] = valid ? rs2::vertex{ xyz[0], xyz[1], xyz[2] } : rs2::vertex{ 0.f, 0.f, 0.f };
        }

        auto host_points = make_textured_host_points( last_device_points, _host_points_xyz.data(), tex_frame, tex_uid );
        if( tex_uid < 0 && ! colors )
            return;
        _device_pc_tex_uid = tex_uid;
        _device_pc_host_points = host_points;
        if( tex_uid >= 0 )
            _device_pc_tex_frame = tex_frame;
        else
        {
            if (!_device_pc_texture)
                _device_pc_texture = std::make_shared< texture_buffer >();
            _device_pc_texture->upload_image(colors.get_width(), colors.get_height(), (void*)colors.get_data(), GL_RGB);
            _device_pc_tex_frame = colors;
        }
    }

    // The Color / IR stream selected as 3D texture (selected_tex_source_uid holds the origin uid): its streams key
    // and last frame, or -1 when the selection is depth, a cloud's own colors, or not streaming yet
    int viewer_model::selected_texture_stream( rs2::video_frame & frame )
    {
        for( auto && s : streams )
        {
            auto origin = streams_origin.find( s.second.profile.unique_id() );
            const bool selected = s.first == selected_tex_source_uid
                               || ( origin != streams_origin.end() && origin->second == selected_tex_source_uid );
            const auto type = s.second.profile.stream_type();
            if( ! selected || s.second.passive || ! s.second.texture || type == RS2_STREAM_DEPTH
                || type == RS2_STREAM_POINT_CLOUD || type == RS2_STREAM_LABELED_POINT_CLOUD )
                continue;
            frame = s.second.texture->get_last_frame( true ).as< video_frame >();
            return frame ? s.first : -1;
        }
        return -1;
    }

    // Texture coordinates (_host_points_uv) of each point, as rs2::pointcloud: vertices in the frame of "from",
    // projected into the texture stream; points invalid in _host_points_xyz (0,0,0) get none
    bool viewer_model::project_to_texture( const rs2::stream_profile & from, const rs2::vertex * vertices,
                                           const rs2::video_frame & tex )
    {
        try
        {
            auto tex_profile = tex.get_profile().as< video_stream_profile >();
            const rs2_intrinsics intr = tex_profile.get_intrinsics();
            const rs2_extrinsics ext = from.get_extrinsics_to( tex_profile );
            _host_points_uv.resize( _host_points_xyz.size() );
            for( size_t i = 0; i < _host_points_xyz.size(); ++i )
            {
                const auto & q = _host_points_xyz[i];
                if( q.x == 0.f && q.y == 0.f && q.z == 0.f )
                {
                    _host_points_uv[i] = { -1.f, -1.f };
                    continue;
                }
                float p[3], px[2];
                rs2_transform_point_to_point( p, &ext, &vertices[i].x );
                if( p[2] <= 0.f )  // behind the texture camera
                {
                    _host_points_uv[i] = { -1.f, -1.f };
                    continue;
                }
                rs2_project_point_to_pixel( px, &intr, p );
                _host_points_uv[i] = { px[0] / intr.width, px[1] / intr.height };
            }
            return true;
        }
        catch( const std::exception & e )
        {
            LOG_DEBUG( "Failed to map the HKR point cloud to the texture stream: " << e.what() );
            _host_points_uv.clear();
            return false;
        }
    }

    // Host points of an HKR cloud from _host_points_xyz, textured by tex when tex_uid >= 0;
    // tex_uid is set to -1 when the cloud cannot be projected into tex
    rs2::points viewer_model::make_textured_host_points( rs2::frame cloud, const rs2::vertex * vertices,
                                                         const rs2::video_frame & tex, int & tex_uid )
    {
        _host_points_uv.clear();
        if( tex_uid >= 0 && ! project_to_texture( cloud.get_profile(), vertices, tex ) )
            tex_uid = -1;
        auto pts = make_host_points( cloud );
        _host_points_uv.clear();
        return pts;
    }

    // Texture the labeled cloud is drawn with (see prepare_labeled_cloud)
    texture_buffer * viewer_model::labeled_cloud_texture()
    {
        if( _lpcl_tex_uid >= 0 )
        {
            auto it = streams.find( _lpcl_tex_uid );
            if( it != streams.end() && it->second.texture )
                return it->second.texture.get();
        }
        return _lpcl_texture.get();
    }

    // Texture the device cloud is drawn with (see prepare_device_cloud)
    texture_buffer * viewer_model::device_cloud_texture()
    {
        if( _device_pc_tex_uid >= 0 )
        {
            auto it = streams.find( _device_pc_tex_uid );
            if( it != streams.end() && it->second.texture )
                return it->second.texture.get();
        }
        return _device_pc_texture.get();
    }

    // Labeled point cloud: points moved from the mapping frame into the depth frame (as the host cloud), over a
    // texture of label colors, once per frame
    void viewer_model::prepare_labeled_cloud()
    {
        rs2::video_frame tex_frame{ rs2::frame() };
        int tex_uid = selected_texture_stream( tex_frame );

        if (last_labeled_points.get_frame_number() == _lpcl_frame_number
            && last_labeled_points.get_timestamp() == _lpcl_timestamp && _lpcl_host_points
            && tex_uid == _lpcl_tex_uid)
            return;
        _lpcl_frame_number = last_labeled_points.get_frame_number();
        _lpcl_timestamp = last_labeled_points.get_timestamp();
        _lpcl_host_points = points();

        auto profile = last_labeled_points.get_profile().as<video_stream_profile>();
        if (!profile)
            return;

        const rs2::vertex* vertices = nullptr;
        const uint8_t* labels = nullptr;
        size_t count = 0;
        int w = 0, h = 0;
        try
        {
            w = last_labeled_points.get_width();
            h = last_labeled_points.get_height();
            vertices = last_labeled_points.get_vertices();
            labels = last_labeled_points.get_labels();
            count = last_labeled_points.size();
        }
        catch (const std::exception& e)
        {
            LOG_ERROR("Failed to read labeled point cloud data: " << e.what());
            return;
        }
        if (w <= 0 || h <= 0)
        {
            LOG_ERROR("Labeled point cloud: invalid dimensions " << w << "x" << h);
            return;
        }
        if (count != size_t(w) * h)
        {
            LOG_WARNING("Labeled point cloud: " << count << " vertices, expected " << w << "x" << h
                                               << "; skipping frame");
            return;
        }

        // The stream of this frame: by its profile, else by its origin (as the texture source)
        auto stream_it = streams.find(profile.unique_id());
        if (stream_it == streams.end())
        {
            auto origin = streams_origin.find(profile.unique_id());
            if (origin != streams_origin.end())
                stream_it = streams.find(origin->second);
        }
        if (stream_it == streams.end() || !stream_it->second.dev)
        {
            LOG_DEBUG("Labeled point cloud: no stream for profile " << profile.unique_id());
            return;
        }
        // p_depth = R^T (p_mapping - T), the inverse of the depth -> mapping extrinsics
        rs2_extrinsics e = { { 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f }, { 0.f, 0.f, 0.f } };
        try
        {
            e = stream_it->second.dev->get_extrinsics_from_depth();
        }
        catch (const std::exception& ex)
        {
            static bool warned = false;
            if (!warned)
            {
                warned = true;
                LOG_WARNING("Labeled point cloud: no depth -> mapping extrinsics (" << ex.what() << "), drawn in the mapping frame");
            }
        }
        const float* r = e.rotation;
        const float* t = e.translation;

        static const auto label_to_color3f = labeled_point_cloud_utilities::get_label_to_color3f();
        _host_points_xyz.resize(count);
        _lpcl_rgb.resize(count * 3);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& v = vertices[i];
            const float invalid = labeled_point_cloud_utilities::invalid_value;
            if (std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z)
                && v.x != invalid && v.y != invalid && v.z != invalid)
            {
                const float d[3] = { v.x - t[0], v.y - t[1], v.z - t[2] };
                _host_points_xyz[i] = { r[0] * d[0] + r[1] * d[1] + r[2] * d[2],
                                        r[3] * d[0] + r[4] * d[1] + r[5] * d[2],
                                        r[6] * d[0] + r[7] * d[1] + r[8] * d[2] };
                if (_host_points_xyz[i].z >= labeled_point_cloud_utilities::saturated_depth)
                    _host_points_xyz[i] = { 0.f, 0.f, 0.f };
            }
            else
                _host_points_xyz[i] = { 0.f, 0.f, 0.f };

            auto c = label_to_color3f.find(static_cast<rs2_point_cloud_label>(labels[i]));
            const float3 color = c != label_to_color3f.end() ? c->second : float3{ 1.f, 1.f, 1.f };
            _lpcl_rgb[i * 3 + 0] = static_cast<uint8_t>(std::min(color.x, 1.f) * 255.f + .5f);
            _lpcl_rgb[i * 3 + 1] = static_cast<uint8_t>(std::min(color.y, 1.f) * 255.f + .5f);
            _lpcl_rgb[i * 3 + 2] = static_cast<uint8_t>(std::min(color.z, 1.f) * 255.f + .5f);
        }
        _lpcl_host_points = make_textured_host_points(last_labeled_points, vertices, tex_frame, tex_uid);
        _lpcl_tex_uid = tex_uid;

        if (tex_uid < 0)
        {
            if (!_lpcl_texture)
                _lpcl_texture = std::make_shared< texture_buffer >();
            _lpcl_texture->upload_image(w, h, _lpcl_rgb.data(), GL_RGB);
        }
    }

    // One HKR cloud through a point-cloud renderer, as the host cloud: shading, matrices, GPU picking
    bool viewer_model::render_hkr_cloud(rs2::gl::pointcloud_renderer& renderer, rs2::points pts, texture_buffer& tex,
                                        float point_size, const rect& viewer_rect, ux_window& win,
                                        matrix4 camera, matrix4 projection, bool pick)
    {
        glPointSize(point_size);

        glBindTexture(GL_TEXTURE_2D, tex.get_gl_handle());
        glEnable(GL_TEXTURE_2D);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, texture_border_mode);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, texture_border_mode);

        renderer.set_option(gl::pointcloud_renderer::OPTION_FILLED, selected_shader != shader_type::points ? 1.f : 0.f);
        renderer.set_option(gl::pointcloud_renderer::OPTION_SHADED, selected_shader == shader_type::diffuse ? 1.f : 0.f);
        renderer.set_matrix(RS2_GL_MATRIX_CAMERA, camera);
        renderer.set_matrix(RS2_GL_MATRIX_PROJECTION, projection);
        renderer.set_option(gl::pointcloud_renderer::OPTION_SELECTED, 0.f);

        auto cursor = win.get_mouse().cursor;
        auto scaled_cursor = cursor;
        scaled_cursor.x *= win.get_scale_factor();
        scaled_cursor.y *= win.get_scale_factor();
        const bool pick_here = pick && viewer_rect.contains(scaled_cursor);
        renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_PICK, pick_here ? 1.f : 0.f);
        if (pick_here)
        {
            renderer.set_option(gl::pointcloud_renderer::OPTION_SCALE_FACTOR, win.get_scale_factor());
            renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_X, cursor.x);
            renderer.set_option(gl::pointcloud_renderer::OPTION_MOUSE_Y, win.framebuf_height() / win.get_scale_factor() - cursor.y);
        }

        pts.apply_filter(renderer);

        bool picked = false;
        if (pick_here && renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_ID) > 0.f)
        {
            float3 p {
                renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_X),
                renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_Y),
                renderer.get_option(gl::pointcloud_renderer::OPTION_PICKED_Z),
            };
            float3 normal {
                renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_X),
                renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_Y),
                renderer.get_option(gl::pointcloud_renderer::OPTION_NORMAL_Z),
            };
            on_point_picked(win, p, normal);
            picked = true;
        }

        glDisable(GL_TEXTURE_2D);
        check_gl_error();
        return picked;
    }

    bool viewer_model::should_texture_frame_be_updated(const rs2::frame& f) const
    {
        return (f.get_profile().stream_type() != RS2_STREAM_LABELED_POINT_CLOUD &&
            ((selected_tex_source_uid == -1 && f.get_profile().format() == RS2_FORMAT_Z16)
                || (f.get_profile().format() != RS2_FORMAT_ANY && is_3d_texture_source(f))));
    }

    void viewer_model::set_polygon_color(Zone zone)
    {
        switch (zone)
        {
        case Zone::Danger:
            glColor3f(red.x, red.y, red.z);
            break;
        case Zone::Warning:
            glColor3f(yellow.x, yellow.y, yellow.z);
            break;
        case Zone::Diagnostic:
            glColor3f(regular_blue.x, regular_blue.y, regular_blue.z);
            break;
        default:
            LOG_ERROR("Invalid zone, got: " << static_cast<int>(zone));
            return;
        }
    }

    std::vector<vertex> viewer_model::init_zone(Zone zone, const frame& frame, float scale_factor)
    {
        std::vector<vertex> points;
        rs2_frame_metadata_value md_value;
        switch (zone)
        {
        case Zone::Danger:
            md_value = RS2_FRAME_METADATA_DANGER_ZONE_POINT_0_X_CORD;
            break;
        case Zone::Warning:
            md_value = RS2_FRAME_METADATA_WARNING_ZONE_POINT_0_X_CORD;
            break;
        case Zone::Diagnostic:
            md_value = RS2_FRAME_METADATA_DIAGNOSTIC_ZONE_POINT_0_X_CORD;
            break;
        default:
            LOG_ERROR("Invalid zone, got: " << static_cast<int>(zone));
            return points;
        }

        // The polygons come from metadata that only the safety product supplies; the D500
        // Mapping stream has none. get_frame_metadata() throws on an unsupported value, and
        // this runs per frame from inside a glBegin block, so probe before reading.
        for( int i = 0; i < 8; ++i )
        {
            if( ! frame.supports_frame_metadata( static_cast< rs2_frame_metadata_value >( md_value + i ) ) )
                return points;   // empty -> caller draws nothing
        }

        // assuming all md values are subsequent 
        vertex x0 = { static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value))) * scale_factor,
                        static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 1))) * scale_factor, 0 };
        vertex x1 = { static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 2))) * scale_factor,
                        static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 3))) * scale_factor, 0 };
        vertex x2 = { static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 4))) * scale_factor,
                        static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 5))) * scale_factor, 0 };
        vertex x3 = { static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 6))) * scale_factor,
                        static_cast<float>(frame.get_frame_metadata(static_cast<rs2_frame_metadata_value>(md_value + 7))) * scale_factor, 0 };
        points = { x0, x1, x2, x3 };
        return points;
    }

    // get a vertex in LPC corrdinates, and transform to openGL corrdinates
    // we can't use the rotation matrix (from the extrinsics) here as this is only a transformation in 2D and not in 3D
    // the transformation we need is expected to stay the same - mirror the values on X and Y axis
    vertex viewer_model::transform_vertex(vertex v, const rect& normalize_from, const rect& unnormalize_to)
    {
        vertex v2 = { 0,0,0 };

        // normalize each value between 0 and 1, v is expected to be within normalize_from
        // note v.y -> v2.x and v.x -> v2.y, this is a part of the transformation
        v2.x = (v.y - normalize_from.x) / normalize_from.w;
        v2.y = (v.x - normalize_from.y) / normalize_from.h;

        // since x and y are normalized to be between 0 and 1, we can use this to mirror them
        v2.x = 1 - v2.x;
        v2.y = 1 - v2.y;

        // 'unnormalize' the values back, so they fit in the wanted frame, unnormalize_to
        v2.x = v2.x * unnormalize_to.w + unnormalize_to.x;
        v2.y = v2.y * unnormalize_to.h + unnormalize_to.y;

        return v2;
    }


    void viewer_model::draw_zone_2d(Zone zone, const rect& draw_within, const frame& frame)
    {
        auto MM_TO_CM_SCALE = 0.1f;  // coords are in mm, converts to cm
        auto zone_to_draw = init_zone(zone, frame, MM_TO_CM_SCALE);
        if( zone_to_draw.empty() )
            return;

        glLineWidth(3.0f);
        glBegin(GL_LINE_LOOP);
        set_polygon_color(zone);

        constexpr GLfloat width = 512; // range of Y values for polygons - -2.56 - +2.56 meters
        constexpr GLfloat height = 640; // range of X values for polygons - 0-6.4 meters
        rect safety_regions_rect = { -256, 0, width, height };  //-256 is the minimum Y value, 0 is the minimum X value, all zones are within this area
        for (vertex& v : zone_to_draw)
        {
            auto vertex = transform_vertex(v, safety_regions_rect, draw_within);
            glVertex2f(vertex.x, vertex.y);
        }

        glEnd();
        glLineWidth(1.0f);
    }

    // Cartesian grid over the occupancy view, rviz Grid-display style, spaced by line_spacing_cm.
    // Extent and origin come from the last-uploaded occupancy frame's real geometry, not an
    // assumed constant. normalized_zoom is remapped the same way texture_buffer::show() remaps
    // texture coordinates when zoomed, so the grid tracks the zoomed image.
    void viewer_model::draw_distance_grid_2d(const rect& draw_within, int line_spacing_cm, const rect& normalized_zoom,
                                              int tex_cols, int tex_rows, float phys_cell_size_cm)
    {
        constexpr int label_step_cm = 100; // labels always every 1m, independent of the line spacing
        if (line_spacing_cm < 1 || tex_cols <= 0 || tex_rows <= 0 || phys_cell_size_cm <= 0.f)
            return;
        // tex_cols = lateral axis, tex_rows = depth/forward (decode_occupancy_cells' layout).
        // Depth starts at 0; lateral is centered on 0 (camera boresight).
        const float width_cm = tex_cols * phys_cell_size_cm;
        const float height_cm = tex_rows * phys_cell_size_cm;
        rect grid_rect = { -width_cm / 2, 0, width_cm, height_cm };
        const rect unit_rect = { 0, 0, 1, 1 };

        // Depth (v.x) only ever affects the normalized Y; lateral (v.y) only ever affects the
        // normalized X - transform_vertex keeps them independent, so each can be solved alone.
        auto depth_frac = [&](float depth_cm_v) { return transform_vertex({ depth_cm_v, 0, 0 }, grid_rect, unit_rect).y; };
        auto lateral_frac = [&](float lateral_cm_v) { return transform_vertex({ 0, lateral_cm_v, 0 }, grid_rect, unit_rect).x; };

        // Map a normalized full-view fraction into the currently zoomed sub-window's fraction,
        // the same remapping texture_buffer::draw_texture() applies to texture coordinates.
        auto zoom_x = [&](float f) { return (f - normalized_zoom.x) / normalized_zoom.w; };
        auto zoom_y = [&](float f) { return (f - normalized_zoom.y) / normalized_zoom.h; };

        auto to_screen_x = [&](float f) { return draw_within.x + clamp(f, 0.f, 1.f) * draw_within.w; };
        auto to_screen_y = [&](float f) { return draw_within.y + clamp(f, 0.f, 1.f) * draw_within.h; };

        // Smallest multiple of step strictly greater than min_val.
        auto first_multiple_after = [](float min_val, int step) {
            return (int(std::floor(min_val / step)) + 1) * step;
        };
        const float lateral_min = -width_cm / 2;
        const float lateral_max = width_cm / 2;

        // Loop-invariant screen-space edges, hoisted out of the per-line loops below.
        const float lateral_min_x = to_screen_x(zoom_x(lateral_frac(lateral_min)));
        const float lateral_max_x = to_screen_x(zoom_x(lateral_frac(lateral_max)));
        const float depth_min_y = to_screen_y(zoom_y(depth_frac(0.f)));
        const float depth_max_y = to_screen_y(zoom_y(depth_frac(height_cm)));

        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(1.f, 1.f, 1.f, 0.6f);
        glLineWidth(1.0f);
        glBegin(GL_LINES);
        for (int depth_cm = line_spacing_cm; depth_cm < height_cm; depth_cm += line_spacing_cm)
        {
            float zy = zoom_y(depth_frac(float(depth_cm)));
            if (zy < 0.f || zy > 1.f)
                continue; // this depth isn't in the current zoom window at all
            float y = to_screen_y(zy);
            glVertex2f(lateral_min_x, y);
            glVertex2f(lateral_max_x, y);
        }
        for (int lateral_cm = first_multiple_after(lateral_min, line_spacing_cm); lateral_cm < lateral_max; lateral_cm += line_spacing_cm)
        {
            float zx = zoom_x(lateral_frac(float(lateral_cm)));
            if (zx < 0.f || zx > 1.f)
                continue; // this lateral offset isn't in the current zoom window at all
            float x = to_screen_x(zx);
            glVertex2f(x, depth_min_y);
            glVertex2f(x, depth_max_y);
        }
        glEnd();
        glDisable(GL_BLEND);
        glColor4f(1.f, 1.f, 1.f, 1.f);

        // Depth-axis labels, pinned to the visible view's own left edge (not the physical
        // lateral edge, which may be scrolled out of view while zoomed).
        auto draw_list = ImGui::GetWindowDrawList();
        for (int depth_cm = label_step_cm; depth_cm < height_cm; depth_cm += label_step_cm)
        {
            float zy = zoom_y(depth_frac(float(depth_cm)));
            if (zy < 0.f || zy > 1.f)
                continue;
            float y = to_screen_y(zy);
            std::string label = rsutils::string::from() << (depth_cm / 100) << "m";
            draw_list->AddText({ draw_within.x + 4, y - 7 }, ImColor(0.f, 0.f, 0.f, 0.95f), label.c_str());
        }

        // Lateral-axis labels, pinned to the visible view's own bottom edge.
        for (int lateral_cm = first_multiple_after(lateral_min, label_step_cm); lateral_cm < lateral_max; lateral_cm += label_step_cm)
        {
            float zx = zoom_x(lateral_frac(float(lateral_cm)));
            if (zx < 0.f || zx > 1.f)
                continue;
            float x = to_screen_x(zx);
            std::string label = rsutils::string::from() << (lateral_cm / 100) << "m";
            draw_list->AddText({ x - 10, draw_within.y + draw_within.h - 16 }, ImColor(0.f, 0.f, 0.f, 0.95f), label.c_str());
        }
    }


}
