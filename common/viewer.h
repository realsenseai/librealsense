// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2017 RealSense, Inc. All Rights Reserved.

#pragma once

#include <unordered_set>
#include "model-views.h"
#include "device-model.h"
#include "subdevice-model.h"
#include "stream-model.h"
#include "post-processing-filters.h"
#include "notifications.h"
#include "health-model.h"
#include "skybox.h"
#include "measurement.h"
#include "updates-model.h"
#include "bag-conversion-helper.h"
#include "assistant/assistant-model.h"
#ifdef ENABLE_STATS
#include "rum-uploader/rum-uploader.h"
#endif
#include <librealsense2/hpp/rs_export.hpp>
#include <librealsense2/hpp/rs_internal.hpp>

namespace rs2
{
    struct popup
    {
        std::string header;
        std::string message;
        std::function< void() > custom_command;

        bool operator==( const popup & p ) const
        {
            return p.message == message;
        }
    };

    class viewer_model;

    class frameset_allocator : public filter
    {
    public:
        frameset_allocator(viewer_model* viewer);
    private:
        viewer_model* owner;
    };

    struct export_model
    {
        template<typename T, size_t sz>
        static export_model make_exporter(std::string name, std::string extension, T (&filters_str)[sz])
        {
            return export_model(name, extension, filters_str, sz);

        }
        std::string name;
        std::string extension;
        std::vector<char> filters;
        std::map<rs2_option, int> options;

    private:
        export_model(std::string name, std::string extension, const char* filters_str, size_t filters_size) : name(name),
            extension(extension), filters(filters_str, filters_str + filters_size) {};
    };

    class viewer_model
    {
        bool _disable_log_to_console = false;

    public:
        void reset_camera(float3 pos = { 0.0f, 0.0f, -1.0f });

        void update_configuration(config_file* new_cfg = nullptr);

        // The left control pane is resizable in the Viewer (see handle_panel_resize); the default is also the minimum
        static constexpr float default_panel_width = 340.f;
        // The pane window is this much wider than the pane, so its scrollbar lands under the top bar's divider
        static constexpr float panel_scrollbar_overhang = 3.f;
        float panel_width = default_panel_width;
        const float panel_y = 50.f;

        // Widgets laid out for the default pane width add this to follow a wider pane
        float panel_extra_width() const { return panel_width - default_panel_width; }

        // Drag the pane's right edge to resize it, between the default width and half the window; the width is
        // kept in the config. Call at the start of each frame, before anything uses panel_width or the mouse.
        void handle_panel_resize( ux_window & window );

        float get_output_height() const { return (float)(not_model->output.get_output_height()); }
        float get_dashboard_width() const { return (float)(not_model->output.get_dashboard_width()); }

        rs2::frame handle_ready_frames(const rect& viewer_rect, ux_window& window, int devices, std::string& error_message);

        ~viewer_model()
        {
            assistant->shutdown();
            // Stopping post processing filter rendering thread
            ppf.stop();
            streams.clear();
        }

        void begin_stream(std::shared_ptr<subdevice_model> d, rs2::stream_profile p);

        std::shared_ptr<texture_buffer> get_last_texture();

        std::vector<frame> get_frames(frame set);
        frame get_3d_depth_source(frame f);
        frame get_3d_texture_source(frame f);

        bool is_3d_depth_source(frame f);
        bool is_3d_texture_source(frame f) const;

        std::shared_ptr<texture_buffer> upload_frame(frame&& f);

        std::map<int, rect> calc_layout(const rect& r);

        // Order the active streams for display: default is by stream type then index
        // (depth, color, ir1, ir2, motion...), unless the user manually re-arranged
        // the tiles - see _streams_order and the per-serial saved arrangements.
        std::vector<stream_model*> order_active_streams(const std::set<stream_model*>& active_streams,
            const std::map<stream_model*, int>& stream_index);

        // Handle drag-to-swap of stream tiles while in re-arrange mode
        void handle_streams_reorder(const std::map<int, rect>& layout, const mouse_info& mouse);

        // Per-camera (serial) tile arrangement persistence in the config file
        std::vector<std::string> get_saved_arrangement(const std::string& serial);
        void persist_stream_arrangements();

        void show_no_stream_overlay(ImFont* font, int min_x, int min_y, int max_x, int max_y);
        void show_no_device_overlay(ImFont* font, int min_x, int min_y);
        void show_rendering_not_supported(ImFont* font_18, int min_x, int min_y, int max_x, int max_y, rs2_format format);

        void show_paused_icon(ImFont* font, int x, int y, int id);
        void show_recording_icon(ImFont* font_18, int x, int y, int id, float alpha_delta);

        void popup_if_error(const ux_window& window, std::string& error_message);

        void show_popup(const ux_window& window, const popup& p);

        void popup_firmware_update_progress(const ux_window& window, const float progress);

        void try_select_pointcloud(ux_window& win);

        void show_3dviewer_header(ux_window& window, rs2::rect stream_rect, bool& paused, std::string& error_message);

        void update_3d_camera(ux_window& win, const rect& viewer_rect, bool force = false);

        // Check if we should render the current frame (sometimes we have information only frames and the frame data itself has no visual affect)
        bool should_render_frame(const rs2::stream_model& model) const;

        // The visible pose stream with a texture, or null
        stream_model * get_visible_pose_stream();

        void show_top_bar(ux_window& window, const rect& viewer_rect, const device_models_list& devices);

        void render_3d_view(const rect& view_rect, ux_window& win,
            std::shared_ptr<texture_buffer> texture, rs2::points points, rs2::labeled_points);

        void render_2d_view(const rect& view_rect, ux_window& win, int output_height,
            ImFont *font1, ImFont *font2, size_t dev_model_num, const mouse_info &mouse, std::string& error_message);

        void gc_streams();

        bool is_option_skipped(rs2_option opt) const;

        void disable_measurements();

        // Held across texture uploads; capture callbacks must use the queue mutex instead.
        std::mutex streams_mutex;
        std::map<int, stream_model> streams;
        std::map<int, int> streams_origin;
        // Alternating Passive Depth interleaves laser-on and laser-off frames on one profile, so each
        // depth/IR stream gets a second tile for the passive class - mapped here from the stream's uid.
        std::map<int, int> passive_streams;
        // Keys the passive tile of a split stream; kept clear of the unique ids the SDK hands out.
        static constexpr int PASSIVE_STREAM_KEY_OFFSET = 0x10000000;
        bool fullscreen = false;
        stream_model* selected_stream = nullptr;
        // When true, stream tiles can be re-arranged by dragging one onto another (toggled from the top bar)
        bool allow_streams_reorder = false;
        std::shared_ptr<syncer_model> syncer;
        post_processing_filters ppf;

        context &ctx;
#ifdef ENABLE_STATS
        rs2::rum_uploader _rum_uploader;  // owns the "Upload now" worker; joins itself in its dtor
#endif
        std::shared_ptr<notifications_model> not_model = std::make_shared<notifications_model>();
        std::shared_ptr<shown_health_errors> health_errors = std::make_shared<shown_health_errors>();
        std::shared_ptr<assistant_model> assistant = std::make_shared<assistant_model>();
        bool is_3d_view = false;
        bool paused = false;
        bool metric_system = true;
        uint32_t ground_truth_r = 1200;

        enum export_type
        {
            ply
        };
        std::map<export_type, export_model> exporters;
        frameset_allocator frameset_alloc;

        void draw_viewport(const rect& viewer_rect,
            ux_window& window, int devices, std::string& error_message,
            std::shared_ptr<texture_buffer> texture, rs2::points  f = rs2::points(), 
            rs2::labeled_points lp = rs2::labeled_points());

        bool allow_3d_source_change = true;
        bool allow_stream_close = true;

        std::array<float3, 4> roi_rect;
        bool draw_plane = false;

        bool draw_frustrum = true;
        bool show_pose_frustum = false;  // the camera frustum of the pose in the 3D view, kept in the settings
        bool support_non_syncronized_mode = true;
        std::atomic<bool> synchronization_enable;
        std::atomic<bool> synchronization_enable_prev_state;

        int selected_depth_source_uid = -1;
        int selected_labeled_points_source_uid = -1;
        int selected_tex_source_uid = -1;
        std::vector<int> last_tex_sources;
        double texture_update_time = 0.0;

        enum class shader_type
        {
            points,
            flat,
            diffuse
        };
        shader_type selected_shader = shader_type::diffuse;

        enum class lpc_points_size
        {
            lpc_small,
            lpc_medium,
            lpc_large
        };
        lpc_points_size selected_lpc_points_size = lpc_points_size::lpc_small;
        bool show_safety_zones_3d = true;

        float dim_level = 1.f;

        bool continue_with_current_fw = false;

        bool select_3d_source = false;
        bool select_tex_source = false;
        bool select_shader_source = false;
        bool show_help_screen = false;
        bool occlusion_invalidation = true;
        bool glsl_available = false;
        bool modal_notification_on = false; // a notification which was expanded
        bool select_lpc_point_size = false;

        press_button_model grid_object_button{ textual_icons::codepen, textual_icons::codepen,
            "Configure Grid", "Configure Grid", false };

        viewer_model(context &ctx_, bool disable_log_to_console = false );

        std::shared_ptr<updates_model> updates;

        std::shared_ptr<bag_conversion_helper> bag_converter = std::make_shared<bag_conversion_helper>();
        std::unordered_set<int> _hidden_options;
        bool _support_ir_reflectivity;

    private:
        std::shared_ptr< subdevice_model > get_frame_subdevice( rs2::frame const & frame ) const;
        rs2::rect project_color_bbox_to_depth( const rs2::rect &    color_bbox,
                                               const uint16_t *     depth_data,
                                               float                depth_scale,
                                               const rs2_intrinsics & depth_intrin,
                                               const rs2_intrinsics & color_intrin,
                                               const rs2_extrinsics & color_to_depth,
                                               const rs2_extrinsics & depth_to_color,
                                               const rs2::rect &    depth_frame_rect );
        void process_object_detection_frames( std::map< int, rs2::frame > & last_frames );
        void update_device_detections( rs2::object_detection_frame const & odf,
                                       rs2::video_frame const & cf,
                                       rs2::depth_frame const & df,
                                       std::shared_ptr< atomic_objects_in_frame > const & objects );
        int od_color_stream_index( device_model const * dev_model ) const;

        void check_permissions();
        void hide_common_options();
        std::vector<popup> _active_popups;

        struct rgb {
            uint32_t r, g, b;
        };

        struct rgb_per_distance {
            float depth_val;
            rgb rgb_val;
        };

        friend class post_processing_filters;
        std::map<int, rect> get_interpolated_layout(const std::map<int, rect>& l);
        void show_icon(ImFont* font_18, const char* label_str, const char* text, int x, int y,
                       int id, const ImVec4& color, const std::string& tooltip = "");
        struct ruler_bounds { float min; float max; };
        void draw_color_ruler(const mouse_info& mouse,
                              const stream_model& s_model,
                              const rect& stream_rect,
                              std::vector<rgb_per_distance> rgb_per_distance_vec,
                              const ruler_bounds& bounds,
                              const std::string& ruler_units);
        // Takes distances by value so the caller can std::move — nth_element
        // partitions in place, avoiding a per-frame copy. Not const: updates
        // the ruler smoothing state that lives on s_model.
        ruler_bounds calculate_ruler_bounds(std::vector<float> distances,
                                            stream_model& s_model);
        // Pairs sampled depth values with the colors the tile shows them in; false when there is nothing to show.
        bool sample_ruler( int stream_key, stream_model & s_model,
                           std::vector< rgb_per_distance > & colors, std::vector< float > & distances );
        static void sample_ruler_pixels( const rs2::video_frame & depth, const rs2::video_frame & colorized,
                                         std::vector< rgb_per_distance > & colors, std::vector< float > & distances );
        struct ruler_samples
        {
            std::vector< rgb_per_distance > colors;
            std::vector< float > distances;
            unsigned long long frame_number = 0;  // depth frame the samples were taken from
            std::chrono::steady_clock::time_point taken;
        };
        // Samples of GPU-colorized tiles, by stream key, taken off a CPU colorization and refreshed a few times a second.
        std::map< int, ruler_samples > _gpu_ruler_samples;
        std::shared_ptr< rs2::colorizer > _ruler_colorizer;

        void set_export_popup(ImFont* large_font, ImFont* font, rect stream_rect, std::string& error_message, config_file& temp_cfg);
        // Picks a 3D depth source when none is selected; returns how many depth streams can be one
        size_t init_depth_uid();
        void init_labeled_points_uid();
        void draw_3d_labeled_points(const rect& viewer_rect, rs2::labeled_points labeled_points);
        typedef std::vector< std::pair< std::string, float3 > > label_legend;
        static label_legend const & lpcl_legend();
        // Name and color of each class set in a RS2_OPTION_SEGMENTATION_CLASS mask
        static label_legend segmentation_legend( int classes );
        // Label color legend of the labeled point cloud or segmentation mask; (x, y) is the corner given by right / bottom
        static void draw_label_legend(float x, float y, bool right, bool bottom, label_legend const & entries);
        // HKR clouds (device point cloud, labeled point cloud) are drawn by the host point-cloud renderer:
        // converted to host-style points (vertices + texture coordinates) over a color texture.
        rs2::points make_host_points(rs2::frame source);
        void prepare_device_cloud();
        texture_buffer * device_cloud_texture();
        int selected_texture_stream( rs2::video_frame & frame );
        bool project_to_texture( const rs2::stream_profile & from, const rs2::vertex * vertices,
                                 const rs2::video_frame & tex );
        rs2::points make_textured_host_points( rs2::frame cloud, const rs2::vertex * vertices,
                                               const rs2::video_frame & tex, int & tex_uid );
        texture_buffer * labeled_cloud_texture();
        void prepare_labeled_cloud();
        bool render_hkr_cloud(rs2::gl::pointcloud_renderer& renderer, rs2::points pts, texture_buffer& tex, float point_size,
                              const rect& viewer_rect, ux_window& win, matrix4 camera, matrix4 projection, bool pick);
        void on_point_picked(ux_window& win, const float3& p, const float3& normal);
        void switch_to_3d_view(ux_window& win, const rect& viewer_rect);
        void switch_to_2d_view();
        bool is_streaming(rs2_stream type) const;
        bool is_stream_streaming(int key) const;
        bool _lpcl_active = false;  // labeled point cloud streaming: went to 3D when it started
        bool _occupancy_active = false;  // occupancy grid streaming: went to 2D when it started
        bool should_texture_frame_be_updated(const rs2::frame& f) const;
        bool is_passive_frame(const rs2::frame& f) const;
        bool is_split_passive_frame( const rs2::frame & f );
        int last_frames_key( const rs2::frame & f );

        streams_layout _layout;
        streams_layout _old_layout;
        std::chrono::high_resolution_clock::time_point _transition_start_time;

        // User-defined display order of the stream tiles (holds stream keys from 'streams').
        // Reconciled against the active streams every frame in order_active_streams().
        std::vector<int> _streams_order;
        // Cached per-camera (serial) tile arrangement, mirrored to the config file. Each value
        // is an ordered list of stream descriptors (see stream_descriptor()).
        std::map<std::string, std::vector<std::string>> _stream_arrangement_by_serial;
        // Drag-to-swap state (valid while allow_streams_reorder is on)
        int _dragged_stream = -1;
        bool _is_dragging_stream = false;
        bool _prev_reorder_mouse_down = false;
        float2 _drag_origin{ 0.f, 0.f };

        // Control pane resize state (see handle_panel_resize)
        float _panel_width_pref = default_panel_width;  // the dragged/saved width, before clamping to the window
        bool _panel_resizing = false;
        bool _panel_prev_mouse_down = false;
        float _panel_grab_offset = 0.f;

        // 3D-Viewer state
        float3 pos = { 0.0f, 0.0f, -0.5f };
        float3 target = { 0.0f, 0.0f, 0.0f };
        float3 up;
        bool fixed_up = true;

        float view[16];
        GLint texture_border_mode = GL_CLAMP_TO_EDGE;

        rs2::points last_points;
        std::shared_ptr<texture_buffer> last_texture;
        
        rs2::labeled_points last_labeled_points;

        // Device point cloud (RS2_STREAM_POINT_CLOUD): rs2::points, or rs2::colored_points with per-point colors
        rs2::frame last_device_points;
        rs2::points _device_pc_host_points;  // host-style copy for the point-cloud renderer
        std::shared_ptr< texture_buffer > _device_pc_texture;
        unsigned long long _device_pc_frame_number = 0;
        double _device_pc_timestamp = 0.;
        int _device_pc_tex_uid = -1;          // streams key of the Color / IR texture of the device cloud, -1 = depth colors
        rs2::frame _device_pc_tex_frame;      // texture of the device cloud, for export
        std::shared_ptr< rs2::filter > _device_pc_frameset_maker;  // device cloud + texture, for export
        std::vector< rs2::texture_coordinate > _host_points_uv;  // optional input of _host_points_maker
        rs2::points _lpcl_host_points;
        std::shared_ptr< texture_buffer > _lpcl_texture;
        std::vector< uint8_t > _lpcl_rgb;
        unsigned long long _lpcl_frame_number = 0;
        int _lpcl_tex_uid = -1;  // streams key of the Color / IR texture of the labeled cloud, -1 = label colors
        double _lpcl_timestamp = 0.;
        std::shared_ptr< rs2::filter > _host_points_maker;
        std::map< int, rs2::stream_profile > _host_points_profiles;
        std::vector< rs2::vertex > _host_points_xyz;  // input of _host_points_maker
        // Colors come from the depth colorizer, as for the host cloud: the cloud's Z goes through a
        // software depth sensor (to give the frame its depth units) and a CPU copy of the colorizer.
        std::vector< uint16_t > _device_pc_z16;
        std::shared_ptr< rs2::software_device > _device_pc_sw_device;
        std::shared_ptr< rs2::software_sensor > _device_pc_sw_sensor;
        rs2::stream_profile _device_pc_sw_profile;
        std::shared_ptr< rs2::frame_queue > _device_pc_sw_queue;
        std::shared_ptr< rs2::colorizer > _device_pc_colorizer;
        rs2::frame _device_pc_colors;  // colorized W x H image of the latest device cloud (3D colors and 2D tile)
        rs2::frame colorize_device_points( int width, int height );
        void update_device_points( rs2::frame pc );

        // Infinite pan / rotate feature:
        bool manipulating = false;
        float2 overflow = { 0.f, 0.f };

        rs2::gl::camera_renderer _cam_renderer;
        rs2::gl::pointcloud_renderer _pc_renderer;
        rs2::gl::pointcloud_renderer _device_pc_renderer;
        rs2::gl::pointcloud_renderer _lpcl_renderer;


        bool _pc_selected = false;


        temporal_event origin_occluded { std::chrono::milliseconds(3000) };

        bool show_skybox = true;
        skybox _skybox;

        measurement _measurements;

        typedef enum class Zone { Danger, Warning, Diagnostic } Zone;
        void set_polygon_color(Zone zone);
        std::vector<vertex> init_zone(Zone zone, const frame& frame, float scale_factor);
        void draw_zone_2d(Zone zone, const rect& draw_within, const frame& frame);
        void draw_zone_3d(Zone zone, const rs2::labeled_points& frame);
        void draw_distance_grid_2d(const rect& draw_within, int line_spacing_cm, const rect& normalized_zoom,
                                    int tex_cols, int tex_rows, float phys_cell_size_cm);
        vertex transform_vertex(vertex v, const rect& normalize_from, const rect& unnormalize_to);
    };
}
