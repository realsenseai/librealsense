// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2017 RealSense, Inc. All Rights Reserved.

#pragma once

#include "rendering.h"
#include "ux-window.h"
#include "rs-config.h"

#define GLFW_INCLUDE_GLU
#include <GLFW/glfw3.h>
#include "opengl3.h"
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <map>
#include <set>
#include <array>
#include <unordered_map>
#include <fstream>
#include <future>
#include <thread>
#include <condition_variable>
#include <functional>

#include "objects-in-frame.h"
#include "processing-block-model.h"
#include "embedded-filter-model.h"

#include "realsense-ui-advanced-mode.h"
#include "fw-update-helper.h"
#include "updates-model.h"
#include "calibration-model.h"
#include <rsutils/time/periodic-timer.h>
#include <rsutils/time/stopwatch.h>
#include <rsutils/number/stabilized-value.h>
#include <rsutils/concurrency/concurrency.h>
#include "option-model.h"
#include "control-model.h"

namespace rs2
{
    std::vector<const char*> get_string_pointers(const std::vector<std::string>& vec);

    bool restore_processing_block(const char* name,
        std::shared_ptr<rs2::processing_block> pb, bool enable = true);

    std::string get_post_processing_device_sensor_name(subdevice_model* sub);

    // True for D500 devices with a wired-up depth-mapping sensor (occupancy grid / labeled point cloud).
    bool device_has_depth_mapping(const device& dev);

    // Perception streams that are still maturing and get a BETA badge in the UI
    bool is_beta_stream(rs2_stream type);

    class frame_queues
    {
    public:
        frame_queue& at(int id)
        {
            std::lock_guard<std::mutex> lock(_lookup_mutex);
            return _queues[id];
        }

        template<class T>
        void foreach(T action)
        {
            std::lock_guard<std::mutex> lock(_lookup_mutex);
            for (auto&& kvp : _queues)
                action(kvp.second);
        }

    private:
        std::unordered_map<int, frame_queue> _queues;
        std::mutex _lookup_mutex;
    };

    // Preserve user selections in UI
    struct subdevice_ui_selection
    {
        int selected_res_id = 0;
        std::map<rs2_stream, std::pair<int, int> > selected_stream_to_res; // used for depth and ir mixed resolutions
        bool is_multiple_resolutions = false; // used for depth and ir mixed resolutions
        int selected_shared_fps_id = 0;
        std::map<int, int> selected_fps_id;
        std::map<int, int> selected_format_id;
    };
    // True when a sensor exposes color streams - a dedicated RGB sensor, or a stereo module that carries
    // them too (D500 dual-RGB, D405). Object-detection overlays and their sensor_is_on flag hang off it.
    bool sensor_has_color_stream( const std::vector< stream_profile > & profiles );
    // True when a sensor exposes depth streams. Some sensors carries both, so this cannot be inferred from the absence of color.
    bool sensor_has_depth_stream( const std::vector< stream_profile > & profiles );

    class subdevice_model : public std::enable_shared_from_this< subdevice_model >
    {
    public:
        void populate_options( const std::string & opt_base_label, bool * options_invalidated, std::string & error_message );

        subdevice_model(device& dev, std::shared_ptr<sensor> s, std::shared_ptr< atomic_objects_in_frame > objects, std::string& error_message, viewer_model& viewer, 
            device_model* dev_model, bool new_device_connected = true);
        ~subdevice_model();

        bool is_there_common_fps();
        bool supports_on_chip_calib();
        bool draw_stream_selection(std::string& error_message);
        bool is_selected_combination_supported();
        void select_resolution( int width, int height, rs2_stream stream = RS2_STREAM_ANY );
        std::vector< stream_profile > get_selected_profiles( bool enforce_inter_stream_policies = true );
        std::vector<stream_profile> get_supported_profiles();
        void stop(std::shared_ptr<notifications_model> not_model);
        void play(const std::vector<stream_profile>& profiles, viewer_model& viewer, std::shared_ptr<rs2::asynchronous_syncer>);
        bool is_synchronized_frame(viewer_model& viewer, const frame& f);
        void update(std::string& error_message, notifications_model& model);
        void draw_options(const std::vector<rs2_option>& drawing_order,
            bool update_read_only_options, std::string& error_message,
            notifications_model& model);
        bool draw_option(rs2_option opt, bool update_read_only_options,
            std::string& error_message, notifications_model& model)
        {
            if (options_metadata.find(opt) != options_metadata.end())
            {
                auto & opt_model = options_metadata.at(opt);
                return opt_model.draw_option(update_read_only_options, streaming, error_message, model);
            }
            return false;
        }

        bool is_paused() const;
        void pause();
        void resume();
        void wait_for_stop();
        bool is_stopping();
        bool open_pending = false;  // a Start waits for a sensor's background stop
        bool stop_requested = false;  // the last stream was unticked
        int clicked_stream = -1;  // the unique id of the Perception stream whose section toggle was clicked

        void update_ui(std::vector<stream_profile> profiles_vec);
        void get_sorted_profiles(std::vector<stream_profile>& profiles);

        template<typename T, typename V>
        bool check_profile(stream_profile p, T cond, std::map<V, std::map<int, stream_profile>>& profiles_map,
            std::vector<stream_profile>& results, V key, int num_streams, stream_profile& def_p);

        void restore_ui_selection() { ui = last_valid_ui; }
        // Mark current selection as valid, baseline for detecting user changes in get_supported_profiles
        void store_ui_selection()
        {
            last_valid_ui = ui;
            prev_stream_enabled = stream_enabled;
        }

        template<typename T>
        bool get_default_selection_index(const std::vector<T>& values, const T& def, int* index)
        {
            auto max_default = values.begin();
            for (auto it = values.begin(); it != values.end(); it++)
            {

                if (*it == def)
                {
                    *index = (int)(it - values.begin());
                    return true;
                }
                if (*max_default < *it)
                {
                    max_default = it;
                }
            }
            *index = (int)(max_default - values.begin());
            return false;
        }
        inline rs2_extrinsics get_extrinsics_from_depth() const { return _extrinsics_from_depth; }

        bool is_depth_calibration_profile() const;

        void repopulate_options();

        // How much wider than the default the control pane is; option rows widen by this much
        float panel_extra_width() const;

        viewer_model& viewer;
        std::function<void()> on_frame = [] {};

        std::ofstream _fout;

        std::shared_ptr<sensor> s;
        device dev;
        bool safety_camera = false;  // the device has a safety sensor; its mapping-stream metadata carries the safety zones
        std::shared_ptr< atomic_objects_in_frame > detected_objects;
        // The device's detection overlay (what the boxes on its color stream read); falls back to this sensor's own
        std::shared_ptr< atomic_objects_in_frame > overlay_objects() const;

        std::map< rs2_option, option_model > options_metadata;
        std::string options_filter;  // live search text filtering the Controls option list by name
        std::vector<std::string> resolutions;
        std::map<int, std::vector<std::string>> fpses_per_stream;
        std::vector<std::string> shared_fpses;
        std::map<int, std::vector<std::string>> formats;
        std::map<int, bool> stream_enabled;
        std::map<int, bool> prev_stream_enabled;
        std::map<int, std::string> stream_display_names;
        bool perception = s->is< perception_sensor >();
        bool incremental_streams = perception && ! dev.is< playback >()
            && ! ( dev.supports( RS2_CAMERA_INFO_CONNECTION_TYPE )
                   && dev.get_info( RS2_CAMERA_INFO_CONNECTION_TYPE ) == std::string( "DDS" ) );
        std::set< rs2_stream > exclusive_streams = perception
            ? std::set< rs2_stream >{ RS2_STREAM_OCCUPANCY, RS2_STREAM_LABELED_POINT_CLOUD, RS2_STREAM_POINT_CLOUD }
            : std::set< rs2_stream >{};

        subdevice_ui_selection ui;
        subdevice_ui_selection last_valid_ui;

        std::vector<std::pair<int, int>> res_values;
        std::map<int, std::vector<int>> fps_values_per_stream;
        std::vector<int> shared_fps_values;
        bool show_single_fps_list = false;
        std::map<int, std::vector<rs2_format>> format_values;

        std::vector<stream_profile> profiles;

        frame_queues queues;
        std::mutex _queue_lock;
        bool _options_invalidated = false;
        int next_option = 0;
        // Reset by option_model::set_option_async on every user-initiated option write.
        // While this stopwatch is fresh, subdevice_model::update() skips its per-frame
        // sync get_option_value() polling so the UI thread doesn't serialize on the
        // per-device USB bus behind an in-flight worker write or options_watcher poll.
        rsutils::time::stopwatch last_user_set_stopwatch;
        std::vector<rs2_option> supported_options;
        bool streaming = false;
        std::map<rs2_stream, bool> streaming_map; // used for depth and ir mixed resolutions
        bool allow_change_resolution_while_streaming = false;
        bool allow_change_fps_while_streaming = false;
        rect normalized_zoom{ 0, 0, 1, 1 };
        rect roi_rect;
        bool auto_exposure_enabled = false;
        float stereo_baseline = -1.f;

        bool roi_checked = false;

        std::atomic<bool> _pause;
        std::atomic<bool> _is_being_recorded{ false };

        bool draw_streams_selector = true;
        bool draw_fps_selector = true;
        bool draw_advanced_mode_prompt = false;

        region_of_interest algo_roi;
        bool show_algo_roi = false;
        float roi_percentage;

        std::shared_ptr<rs2::colorizer> depth_colorizer;
        std::shared_ptr<rs2::yuy_decoder> yuy2rgb;
        std::shared_ptr<rs2::m420_decoder> m420_to_rgb;
        std::shared_ptr<rs2::nv12_decoder> nv12_to_rgb;
        std::shared_ptr<rs2::mjpeg_decoder> mjpeg_to_rgb;
        std::shared_ptr<rs2::y411_decoder> y411;

        std::vector<std::shared_ptr<processing_block_model>> post_processing;
        bool post_processing_enabled = true;
        std::vector<std::shared_ptr<processing_block_model>> const_effects;

        std::vector<std::shared_ptr<embedded_filter_model>> embedded_filters;
        bool embedded_filters_enabled = true;

        // UI state for the Temporal Filter DPP "structured API" panel (gated on
        // RS2_COMPOSITE_OPTION_TEMPORAL_FILTER_DPP support - see device-model.cpp). Widget
        // values change locally until "Apply" issues one atomic set_composite_option() call.
        bool temporal_filter_dpp_populated = false;
        int temporal_filter_dpp_enabled = 0;
        float temporal_filter_dpp_smooth_alpha = 0.4f;
        int temporal_filter_dpp_smooth_delta = 20;
        int temporal_filter_dpp_persistency_index = 3;

        bool uvmapping_calib_full = false;
        device_model* dev_model;
        std::string _opt_base_label;

        // Single per-subdevice worker that serializes every FW option write on this
        // sensor. Replaces the per-option threads from earlier in this PR:
        //   - Cross-option ordering is now FIFO (no races on the per-device USB bus).
        //   - The dispatcher action runs try_sleep(200ms) after each set_option, which
        //     enforces the protective FW-write floor uniformly (slider drag, checkbox,
        //     calibration — all paths).
        //   - on_chip_calib routes through this same dispatcher via invoke_and_wait so
        //     calibration writes can't interleave with concurrent UI writes.
        // shared_ptr so option_model copies (the map[id] = create_option_model(...)
        // insertion) hold the same instance. Declared after options_metadata so it is
        // destroyed first; ~dispatcher stops/joins the worker before option_models go
        // away, keeping in-flight actions UAF-safe.
        std::shared_ptr< dispatcher > _set_dispatcher;

        std::shared_ptr< dispatcher > set_dispatcher() const { return _set_dispatcher; }

        rs2_stream stream_type_of(int unique_id) const;   // profile stream type for a unique id (ANY if not found)
        void close_unticked();  // closes the running streams that are no longer ticked
        void draw_module_dot( ImVec2 center ) const;  // a dot at `center` while the camera runs a stream type for this module
        void update_running();  // reads the sensor's get_camera_active_streams() in the background, once a second for a few seconds after a stream opens or closes
        // A Perception stream is a section of the device model: its on/off toggle (the click is handled with the other
        // stream selections) and its resolution, format and rate
        void draw_stream_toggle( int uid, std::string const & title, ImVec2 pos, float windows_width, ux_window & window );
        void draw_stream_body( int uid, control_draw_context & ctx );

    private:
        stream_profile const * pick_perception_profile( int uid );
        void keep_offered_pair( int uid, bool keep_format );
        std::set< rs2_stream > _running;  // the stream types the last good read found
        std::future< std::set< rs2_stream > > _running_read;  // off the UI thread: on USB a read powers the Mapping interface up and down
        rsutils::time::periodic_timer _running_timer{ std::chrono::seconds( 1 ) };
        size_t _opened = 0;  // streams the Viewer had open at the last update_running()
        int _body_uid = -1;  // the Perception stream whose section body draws_streams_and_formats is drawing
        std::vector<int> get_common_fps() const;
        bool draw_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1);
        bool draw_fps(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1);
        bool draw_streams_and_formats(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1);
        bool draw_res_stream_formats(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1);
        bool draw_resolutions_combo_box_multiple_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1,
            rs2_stream stream_type);
        bool draw_formats_combo_box_multiple_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1,
            rs2_stream stream_type);
        bool is_multiple_resolutions_supported() const;
        bool is_d585s() const;
        bool has_color_streams() const;
        bool ir_shares_depth_resolution() const;
        void sync_ir_to_depth_resolution();
        // In the split resolution UI: whether the profile has the resolution selected for its stream
        bool is_selected_resolution( const video_stream_profile & profile ) const;
        bool is_decimation_enabled() const;
        void refresh_multiple_resolutions_state();
        void apply_decimation_resolution_defaults();
        bool decimation_restricts_stream(rs2_stream stream) const;
        int get_res_id_in_resolutions_array(const std::vector<const char*>& res_chars, const std::pair<int, int>& res) const;
        std::pair<int, int> get_resolution_from_res_chars_id(const std::vector<const char*>& res_chars, int id_in_res_chars) const;
        std::pair<int, int> get_max_resolution(rs2_stream stream) const;
        void sort_resolutions(std::vector<std::pair<int, int>>& resolutions) const;
        bool is_ir_calibration_profile() const;
        // True when this subdevice exposes the dual-RGB configuration (two color streams alongside
        // the stereo IR streams). On the D401 GMSL the two imagers each stream mono IR (Y8) OR Bayer
        // color (BA81) - not both - so color and infrared are mutually exclusive on the imager nodes;
        // depth is a separate node and coexists with either group.
        bool is_dual_color_subdevice() const;
        // The D401 GMSL streams in exactly ONE mode at a time, selected by the color format:
        //   RAW / dual-RGB : a color stream in RS2_FORMAT_RGB8 (BA81 -> rggb). Both imagers are
        //                    Bayer, so mono IR is unavailable and the raw-only 2nd color pin (Color 1)
        //                    is available.
        //   ISP / stereo   : color in YUYV/BGR8/RGBA8/BGRA8 (FW-processed). Coexists with IR1/IR2;
        //                    the raw-only Color 1 is unavailable.
        // Depth is a separate node and coexists with either mode.
        int        stream_index_of(int unique_id) const;  // profile stream index for a unique id (0 if not found)
        bool color_uid_is_raw(int unique_id) const;   // this color uid's selected format is RGB8
        // Raw dual-RGB mode is active iff the second color stream (Color 1, index >= 1) is enabled. A lone
        // Color 0 (any format, including RGB8) is ISP color and coexists with infrared.
        bool dual_rgb_active() const;
        // Reconcile the single-mode invariant after `changed_unique_id` toggled or changed format:
        // uncheck streams that can't coexist with it and couple the two color pins to the same format.
        void enforce_dual_color_ir_exclusion(int changed_unique_id);
        // True when `unique_id`'s checkbox should be greyed out given the current mode (IR while raw
        // dual-RGB is active; the raw-only Color 1 while IR is active).
        bool is_stream_mode_locked(int unique_id) const;
        // The device publishes a separate aligned-depth stream (DDS) only while the mode is on, so its
        // checkbox stays disabled until then. False for devices that carry aligned depth on one stream.
        bool is_aligned_depth_stream_off(int unique_id) const;
        void set_extrinsics_from_depth_if_needed();
        bool is_post_processing_enabled_in_config_file() const;
        void avoid_streaming_on_embedded_filters_not_matching_configuration() const;
        bool hide_resolutions(const stream_profile& profile) const;
        // used in method get_max_resolution per stream
        std::map<rs2_stream, std::vector<std::pair<int, int>>> resolutions_per_stream;

        const float SHORT_RANGE_MIN_DISTANCE = 0.05f; // 5 cm
        const float SHORT_RANGE_MAX_DISTANCE = 4.0f;  // 4 meters
        rs2_extrinsics _extrinsics_from_depth;
        std::atomic_bool _destructing;
        // Guards options_metadata between the UI thread, the only one adding and erasing, and the options-changed callback
        std::mutex _options_mutex;
        std::mutex _stop_mutex;
        std::future<void> _stop_future;

        // Process-wide singleton background worker that drains the JSON config-save
        // block off the UI thread. Coalescing: keyed by an opaque void* (subdevice
        // identity) — if a save for the same subdevice is already pending, the newer
        // lambda replaces it, so a slider drag posting many _options_invalidated events
        // still produces at most one save pass per wake-up cycle. Nested + private so
        // it stays an implementation detail of subdevice_model.
        class config_save_worker
        {
        public:
            static config_save_worker & instance();

            config_save_worker( config_save_worker const & ) = delete;
            config_save_worker & operator=( config_save_worker const & ) = delete;

            void post( void * key, std::function< void() > job );
            void cancel( void * key );

        private:
            config_save_worker();
            ~config_save_worker();
            void run();

            std::mutex _mtx;
            std::condition_variable _cv;
            std::map< void *, std::function< void() > > _pending;
            bool _stop = false;
            std::thread _worker;  // declared last so other members are init'd before run() starts
        };
    };
}
