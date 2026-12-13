// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2024 RealSense, Inc. All Rights Reserved.

#include "post-processing-filters-list.h"
#include "post-processing-block-model.h"
#ifdef BUILD_WITH_CLOSE_RANGE_DEPTH
#include "close-range-depth-filter.h"
#include "rs-depth-range-loader.h"
#endif
#include <imgui_internal.h>
#include <realsense_imgui.h>

#include "metadata-helper.h"
#include "subdevice-model.h"
#include <rsutils/accelerators/gpu.h>

namespace rs2
{
    // --- subdevice_model::config_save_worker ---------------------------------------------------
    // Defined out-of-line; the class is declared as a private nested type in subdevice-model.h.

    subdevice_model::config_save_worker & subdevice_model::config_save_worker::instance()
    {
        static config_save_worker w;
        return w;
    }

    subdevice_model::config_save_worker::config_save_worker()
        : _worker( [this] { run(); } )
    {
    }

    subdevice_model::config_save_worker::~config_save_worker()
    {
        {
            std::lock_guard< std::mutex > lk( _mtx );
            _stop = true;
        }
        _cv.notify_one();
        if( _worker.joinable() ) _worker.join();
    }

    void subdevice_model::config_save_worker::post( void * key, std::function< void() > job )
    {
        {
            std::lock_guard< std::mutex > lk( _mtx );
            _pending[key] = std::move( job );
        }
        _cv.notify_one();
    }

    void subdevice_model::config_save_worker::cancel( void * key )
    {
        std::lock_guard< std::mutex > lk( _mtx );
        _pending.erase( key );
    }

    void subdevice_model::config_save_worker::run()
    {
        for( ;; )
        {
            std::vector< std::function< void() > > jobs;
            bool stopping = false;
            {
                std::unique_lock< std::mutex > lk( _mtx );
                _cv.wait( lk, [this] { return _stop || ! _pending.empty(); } );
                stopping = _stop;
                for( auto & kv : _pending ) jobs.push_back( std::move( kv.second ) );
                _pending.clear();
            }
            for( auto & job : jobs )
            {
                try { job(); } catch( ... ) {}
            }
            if( stopping ) return;
        }
    }

    // -------------------------------------------------------------------------------------------

    std::vector<const char*> get_string_pointers(const std::vector<std::string>& vec)
    {
        std::vector<const char*> res;
        for (auto&& s : vec) res.push_back(s.c_str());
        return res;
    }

    std::string get_post_processing_device_sensor_name(subdevice_model* sub)
    {
        std::stringstream ss;
        ss << configurations::viewer::post_processing
            << "." << sub->dev.get_info(RS2_CAMERA_INFO_NAME)
            << "." << sub->s->get_info(RS2_CAMERA_INFO_NAME);
        return ss.str();
    }

    bool device_has_depth_mapping(const device& dev)
    {
        return dev.supports(RS2_CAMERA_INFO_PRODUCT_LINE)
            && std::string(dev.get_info(RS2_CAMERA_INFO_PRODUCT_LINE)) == "D500";
    }

    bool is_beta_stream(rs2_stream type)
    {
        return type == RS2_STREAM_OCCUPANCY
            || type == RS2_STREAM_LABELED_POINT_CLOUD
            || type == RS2_STREAM_POINT_CLOUD
            || type == RS2_STREAM_OBJECT_DETECTION;
    }

    void subdevice_model::update_running()
    {
        std::vector< int > opened;  // SDK-side, no camera read; a switch keeps the count, so compare the streams
        for( auto const & p : s->get_active_streams() )
            opened.push_back( p.unique_id() );
        if( opened != _opened )
        {
            _opened = opened;
            dev_model->running_window.start();
        }
        if( _running_read.valid() && _running_read.wait_for( std::chrono::seconds( 0 ) ) == std::future_status::ready )
        {
            try
            {
                auto const running = _running_read.get();
                _running.clear();
                for( auto const & p : running )
                {
                    _running.insert( p.stream_type() );
                    // Not streaming, so the camera runs it for a Perception stream: when that profile is new, Start opens it
                    auto const v = p.as< video_stream_profile >();
                    if( streaming || perception || ! v
                        || std::any_of( _camera_profiles.begin(), _camera_profiles.end(), [&]( const stream_profile & b ) {
                               auto const bv = b.as< video_stream_profile >();
                               return bv && bv.unique_id() == v.unique_id() && bv.width() == v.width() && bv.height() == v.height() && bv.fps() == v.fps();
                           } ) )
                        continue;
                    auto const res = std::find( res_values.begin(), res_values.end(), std::make_pair( v.width(), v.height() ) );
                    if( ui.is_multiple_resolutions )
                        ui.selected_stream_to_res[v.stream_type()] = { v.width(), v.height() };
                    else if( res != res_values.end() )
                        ui.selected_res_id = static_cast< int >( res - res_values.begin() );
                    auto const & fpses = show_single_fps_list ? shared_fps_values : fps_values_per_stream[p.unique_id()];
                    auto const fps = std::find( fpses.begin(), fpses.end(), v.fps() );
                    if( fps != fpses.end() )
                        ( show_single_fps_list ? ui.selected_shared_fps_id : ui.selected_fps_id[p.unique_id()] )
                            = static_cast< int >( fps - fpses.begin() );
                }
                _camera_profiles = running;
            }
            catch( const std::exception & e )  // keeps the last good read
            {
                LOG_DEBUG( "Reading the running streams of " << s->get_info( RS2_CAMERA_INFO_NAME ) << " failed: " << e.what() );
            }
        }
        // One read per device every 100 ms: the sensors take turns, each waiting its own turn before the device's tick
        if( _running_read.valid() || dev_model->running_window.has_expired()
            || _running_since.get_elapsed() < dev_model->subdevices.size() * running_read_period || ! dev_model->running_timer )
            return;
        _running_since.reset();
        _running_read = std::async( std::launch::async, [sensor = s]
        {
            return sensor->get_camera_active_streams();
        } );
    }

    void subdevice_model::draw_module_dot( ImVec2 center ) const
    {
        std::string text;
        for( auto type : _running )
            text += ( text.empty() ? "Active: " : ", " ) + std::string( rs2_stream_to_string( type ) );
        if( text.empty() )
            return;
        ImGui::GetWindowDrawList()->AddCircleFilled( center, 3.5f, ImColor( greenish ) );
        if( ImGui::IsMouseHoveringRect( { center.x - 8, center.y - 8 }, { center.x + 8, center.y + 8 } ) )
            RsImGui::CustomTooltip( "%s", text.c_str() );
    }

    // A Perception stream is one profile: when its format and rate don't meet in a profile, the one the user just
    // changed stays and the other moves (at startup the format moves)
    void subdevice_model::keep_offered_pair( int uid, bool keep_format )
    {
        auto const & fpses = fps_values_per_stream[uid];
        auto const & formats_of = format_values[uid];
        if( fpses.empty() || formats_of.empty() )
            return;
        int & format_id = ui.selected_format_id[uid];
        int & fps_id = ui.selected_fps_id[uid];
        auto const offered = [&]( int i, int j )
        {
            return std::any_of( profiles.begin(), profiles.end(), [&]( const stream_profile & p )
                                { return p.unique_id() == uid && p.format() == formats_of[i] && p.fps() == fpses[j]; } );
        };
        if( offered( format_id, fps_id ) )
            return;
        for( int k = 0; k < (int)( keep_format ? fpses.size() : formats_of.size() ); ++k )
            if( keep_format ? offered( format_id, k ) : offered( k, fps_id ) )
            {
                ( keep_format ? fps_id : format_id ) = k;
                return;
            }
        for( int j = 0; j < (int)fpses.size(); ++j )
            for( int i = 0; i < (int)formats_of.size(); ++i )
                if( offered( i, j ) )
                {
                    format_id = i;
                    fps_id = j;
                    return;
                }
    }

    static void draw_beta_badge( bool same_line = true )
    {
        if( same_line )
            ImGui::SameLine();
        RsImGui::BetaBadge("Beta feature - still maturing, behavior and output may change");
    }

    // The camera's Object Detection Distance control only turns the FW calculation on or off; the combo adds the
    // viewer's own estimate as a third choice and drives the overlay from the chosen mode
    static bool draw_detection_distance_combo( option_model & opt_model, std::string & error_message,
                                               notifications_model & model )
    {
        // The overlay state is the device's (shared by its color subdevice), not this sensor's own: on D500 the
        // control sits on the Perception sensor while the boxes are drawn on the RGB stream
        auto const objects = opt_model.dev->overlay_objects();
        if( ! objects )
            return false;

        static const char * const labels[] = { "Off", "Application", "Camera" };
        static const detection_distance_source sources[] = { detection_distance_source::none,
                                                             detection_distance_source::application,
                                                             detection_distance_source::camera };

        std::string const txt = rsutils::string::from() << opt_model.shown_name << ":";
        float const combo_position_x = ImGui::GetCursorPosX() + ImGui::CalcTextSize( txt.c_str() ).x + 5;
        ImGui::Text( "%s", txt.c_str() );
        if( ImGui::IsItemHovered() )
            RsImGui::CustomTooltip( "Distance shown on the object detection boxes\n"
                                    "Off: no distance\n"
                                    "Application: estimated by the application from the depth stream\n"
                                    "Camera: calculated by the camera" );

        ImGui::SameLine();
        ImGui::SetCursorPosX( combo_position_x );
        ImGui::PushItemWidth( ImGui::GetContentRegionAvail().x - 25 );
        ImGui::PushStyleColor( ImGuiCol_TextSelectedBg, { 1, 1, 1, 1 } );

        int selected = 0;
        for( int i = 0; i < 3; ++i )
            if( sources[i] == objects->distance_source )
                selected = i;

        bool changed = false;
        try
        {
            if( RsImGui::CustomComboBox( opt_model.id.c_str(), &selected, labels, 3 ) )
            {
                objects->distance_source = sources[selected];
                model.add_log( rsutils::string::from() << "Setting Object Detection Distance to " << labels[selected] );
                // A recording replays the FW distances it captured; only a live camera takes the control
                float const control_value = detection_distance_control_value( sources[selected] );
                if( ! opt_model.dev->dev.is< playback >() && opt_model.value_as_float() != control_value )
                    opt_model.set_option_async( opt_model.opt, control_value );
                changed = true;
            }
        }
        catch( const error & e )
        {
            error_message = error_to_string( e );
        }

        ImGui::PopStyleColor();
        ImGui::PopItemWidth();
        return changed;
    }

    void subdevice_model::populate_options( const std::string & opt_base_label,
                                            bool * options_invalidated,
                                            std::string & error_message )
    {
        try
        {
            auto supported_options = s->get_supported_option_values();
            for( rs2::option_value option : supported_options )
            {
                // Build the model first and insert only on success: options that cannot be
                // queried (e.g. a MIPI color control with no V4L2 CID mapping) throw here, and
                // map::operator[] would otherwise leave a default-constructed (null-endpoint)
                // entry that crashes subdevice_model::update(). Isolate per option so one bad
                // control does not drop the rest.
                try
                {
                    auto model = create_option_model( option, opt_base_label, this, s, options_invalidated, error_message );
                    options_metadata[option->id] = std::move( model );
                }
                catch( const std::exception & e )
                {
                    if( viewer.not_model )
                        viewer.not_model->add_log( e.what(), RS2_LOG_SEVERITY_WARN );
                }
            }

            auto distance_opt = options_metadata.find( RS2_OPTION_OBJECT_DETECTION_DISTANCE );
            auto const overlay = overlay_objects();
            if( distance_opt != options_metadata.end() && overlay )
            {
                distance_opt->second.custom_draw_method = draw_detection_distance_combo;
                // Start from the camera's control; a repopulate keeps Application, the one choice the control can't show
                overlay->distance_source
                    = follow_detection_distance_control( overlay->distance_source,
                                                         distance_opt->second.value_as_float() );
            }

            s->on_options_changed( [this]( const options_list & list )
            {
                for( auto changed_option : list )
                {
                    auto it = options_metadata.find( changed_option->id );
                    if( it != options_metadata.end() && ! _destructing ) // Callback runs in different context, check options_metadata still valid
                    {
                        it->second.update_value( changed_option, *viewer.not_model );
                    }
                }
            } );
        }
        catch( const std::exception & e )
        {
            if( viewer.not_model )
                viewer.not_model->add_log( e.what(), RS2_LOG_SEVERITY_WARN );
        }
    }

    bool sensor_has_color_stream( const std::vector< stream_profile > & profiles )
    {
        return std::any_of( profiles.begin(), profiles.end(),
                            []( const stream_profile & p ) { return p.stream_type() == RS2_STREAM_COLOR; } );
    }

    bool sensor_has_depth_stream( const std::vector< stream_profile > & profiles )
    {
        return std::any_of( profiles.begin(), profiles.end(),
                            []( const stream_profile & p ) { return p.stream_type() == RS2_STREAM_DEPTH; } );
    }

    subdevice_model::subdevice_model(
        device& dev,
        std::shared_ptr<sensor> s,
        std::shared_ptr< atomic_objects_in_frame > device_detected_objects,
        std::string& error_message,
        viewer_model& viewer,
        device_model* dev_model,
        bool new_device_connected
    )
        : s(s), dev(dev), ui(), last_valid_ui(), dev_model(dev_model),
        streaming(false), _pause(false),
        depth_colorizer(std::make_shared<rs2::gl::colorizer>()),
        yuy2rgb(std::make_shared<rs2::gl::yuy_decoder>()),
        m420_to_rgb(std::make_shared<rs2::gl::m420_decoder>()),
        nv12_to_rgb(std::make_shared<rs2::gl::nv12_decoder>()),
        mjpeg_to_rgb(std::make_shared<rs2::mjpeg_decoder>()),
        y411(std::make_shared<rs2::gl::y411_decoder>()),
        viewer(viewer),
        detected_objects(device_detected_objects),
        _destructing( false ),
        // Queue capacity is generous: even rapid slider drags coalesce into at most one
        // queued job per option (see option_model::set_option_async), so realistically
        // depth ≪ 16.
        _set_dispatcher( std::make_shared< dispatcher >( 64u, "subdevice-set-option" ) )
    {
        _running_since.reset( {} );  // the first read isn't delayed
        // dispatcher's worker thread starts in _was_stopped=true; invoke() is a
        // silent no-op until start() is called. (The header comment claiming it
        // "starts out 'started'" disagrees with the constructor in src/dispatcher.cpp.)
        _set_dispatcher->start();
        supported_options = s->get_supported_options();
        for (auto&& dev_sensor : dev.query_sensors())
            safety_camera |= dev_sensor.is<safety_sensor>();
        restore_processing_block("colorizer", depth_colorizer);
        restore_processing_block("yuy2rgb", yuy2rgb);
        restore_processing_block("m420_to_rgb", m420_to_rgb);
        restore_processing_block("nv12_to_rgb", nv12_to_rgb);
        restore_processing_block("y411", y411);

        post_processing_enabled = is_post_processing_enabled_in_config_file();

        try
        {
            if (s->supports(RS2_OPTION_ENABLE_AUTO_EXPOSURE))
                auto_exposure_enabled = s->get_option(RS2_OPTION_ENABLE_AUTO_EXPOSURE) > 0;
        }
        catch (...)
        {

        }

        try
        {
            if (s->supports(RS2_OPTION_STEREO_BASELINE))
                stereo_baseline = s->get_option(RS2_OPTION_STEREO_BASELINE);
        }
        catch (...) {}

        bool const is_rgb_camera = s->is< color_sensor >();

        // The close-range improver must run before get_recommended_filters() (decimation, spatial, temporal…).
        // Decimation halves depth resolution while leaving IR unchanged; the mismatch would
        // trigger the resolution guard in close_range_depth_improver::apply() and silently skip the improver.
#ifdef BUILD_WITH_CLOSE_RANGE_DEPTH
        if( !is_rgb_camera && s->supports( RS2_OPTION_STEREO_BASELINE ) )
        {
            auto block = std::make_shared< close_range_depth_filter >();
            auto model = std::make_shared< processing_block_model >(
                this, "Improved Close Range Depth", block,
                [block]( rs2::frame f ) { return block->process( f ); },
                error_message, false );

            if( ! get_rs_depth_range_loader().is_loaded() )
            {
                model->available = []() { return false; };
                model->unavailable_tooltip = "Improved Close Range Depth library not found; install librealsense2-enhanced-depth package";
            }
            else if( !rsutils::rs2_is_cuda_available() )
            {
                model->available = []() { return false; };
                model->unavailable_tooltip = "Improved Close Range Depth requires CUDA (not detected on this system)";
            }
            else
            {
                // Safe to capture this: the lambda lives in model which lives in post_processing,
                // a member of this subdevice_model — so the lambda cannot outlive its owner.
                model->available = [this]()
                {
                    // Resolution check — VGA (640x480) minimum
                    if( ui.is_multiple_resolutions )
                    {
                        // Per-stream resolutions: check depth and IR independently
                        auto check = [&]( rs2_stream stream ) {
                            auto it = ui.selected_stream_to_res.find( stream );
                            if( it == ui.selected_stream_to_res.end() ) return false;
                            return it->second.first >= 640 && it->second.second >= 480;
                        };
                        if( !check( RS2_STREAM_DEPTH ) || !check( RS2_STREAM_INFRARED ) )
                            return false;
                    }
                    else if( !res_values.empty()
                             && ui.selected_res_id >= 0
                             && ui.selected_res_id < static_cast< int >( res_values.size() ) )
                    {
                        const auto& res = res_values.at( ui.selected_res_id );
                        if( res.first < 640 || res.second < 480 )
                            return false;
                    }

                    bool depth = false, ir1 = false, ir2 = false;
                    for( auto& p : profiles )
                    {
                        auto it = stream_enabled.find( p.unique_id() );
                        if( it == stream_enabled.end() || !it->second ) continue;
                        if( p.stream_type() == RS2_STREAM_DEPTH ) depth = true;
                        else if( p.stream_type() == RS2_STREAM_INFRARED && p.stream_index() == 1 ) ir1 = true;
                        else if( p.stream_type() == RS2_STREAM_INFRARED && p.stream_index() == 2 ) ir2 = true;
                    }
                    return depth && ir1 && ir2;
                };
                model->unavailable_tooltip = "Depth, IR Left/Right streams have to be enabled at VGA or higher resolution";
            }

            post_processing.push_back( model );
        }
#endif

        for (auto&& f : s->get_recommended_filters())
        {
            auto shared_filter = std::make_shared<filter>(f);
            auto model = std::make_shared<processing_block_model>(
                this, shared_filter->get_info(RS2_CAMERA_INFO_NAME), shared_filter,
                [=](rs2::frame f) { return shared_filter->process(f); }, error_message);

            if (shared_filter->is<hole_filling_filter>())
                model->enable(false);

            if (shared_filter->is<sequence_id_filter>())
                model->enable(false);

            if (shared_filter->is<decimation_filter>())
            {
                if (is_rgb_camera)
                    model->enable(false);
            }

            if( shared_filter->is< rotation_filter >() )
                model->enable( false );

            if (shared_filter->is<threshold_filter>())
            {
                if (s->supports(RS2_CAMERA_INFO_PRODUCT_ID))
                {
                    // using short range for D405
                    std::string device_pid = s->get_info(RS2_CAMERA_INFO_PRODUCT_ID);
                    if (device_pid == "0B5B")
                    {
                        auto threshold_pb = shared_filter->as<threshold_filter>();
                        threshold_pb.set_option(RS2_OPTION_MIN_DISTANCE, SHORT_RANGE_MIN_DISTANCE);
                        threshold_pb.set_option(RS2_OPTION_MAX_DISTANCE, SHORT_RANGE_MAX_DISTANCE);
                    }
                }
                model->enable( false );
            }

            if (shared_filter->is<hdr_merge>())
            {
                // processing block will be skipped if the requested option is not supported
                if (std::find(supported_options.begin(), supported_options.end(), RS2_OPTION_SEQUENCE_ID) == supported_options.end())
                    continue;
            }

            post_processing.push_back(model);
        }

        for (auto&& f : s->query_embedded_filters())
        {
            auto shared_filter = std::make_shared<embedded_filter>(f);

            auto model = std::make_shared<embedded_filter_model>(
                this, shared_filter->get_type(), shared_filter, viewer, error_message);

            // is_multiple_resolutions_supported() reads the composite enabled state on the draw
            // path, so seed it here rather than waiting for the editor's first draw.
            model->sync_decimation_filter_dpp_state( error_message );

            embedded_filters.push_back(model);
        }

        if (is_rgb_camera)
        {
            for (auto& create_filter : post_processing_filters_list::get())
            {
                auto filter = create_filter();
                if (!filter)
                    continue;
                filter->start(*this);
                std::shared_ptr< processing_block_model > model(
                    new post_processing_block_model{
                        this, filter,
                        [=](rs2::frame f) { return filter->process(f); },
                        error_message
                    });
                post_processing.push_back(model);
            }
        }

        auto colorizer = std::make_shared<processing_block_model>(
            this, "Depth Visualization", depth_colorizer,
            [=](rs2::frame f) { return depth_colorizer->colorize(f); }, error_message);
        const_effects.push_back(colorizer);


        if (s->supports(RS2_CAMERA_INFO_PRODUCT_ID))
        {
            std::string device_pid = s->get_info(RS2_CAMERA_INFO_PRODUCT_ID);

            // using short range for D405
            if (device_pid == "0B5B")
            {
                std::string error_msg;
                depth_colorizer->set_option(RS2_OPTION_MIN_DISTANCE, SHORT_RANGE_MIN_DISTANCE);
                depth_colorizer->set_option(RS2_OPTION_MAX_DISTANCE, SHORT_RANGE_MAX_DISTANCE);
            }
        }

        // Hack to restore "Enable Histogram Equalization" flag if needed.
        // The flag is set to true by colorizer constructor, but setting min/max_distance options above or during
        // restore_processing_block earlier, causes the registered observer to unset it, which is not the desired
        // behaviour. Observer should affect only if a user is setting the values after construction phase is over.
        if (depth_colorizer->supports(RS2_OPTION_VISUAL_PRESET))
        {
            auto option_value = depth_colorizer->get_option(RS2_OPTION_VISUAL_PRESET);
            depth_colorizer->set_option(RS2_OPTION_VISUAL_PRESET, option_value);
        }

        // Each preset also assigns color scheme, min/max and equalization, so the re-set above
        // discards what restore_processing_block applied. Re-apply those, equalization last -
        // setting min/max unsets it through the observers.
        auto & cfg = config_file::instance();
        for( auto opt : { RS2_OPTION_COLOR_SCHEME,
                          RS2_OPTION_MIN_DISTANCE,
                          RS2_OPTION_MAX_DISTANCE,
                          RS2_OPTION_HISTOGRAM_EQUALIZATION_ENABLED } )
        {
            if( ! depth_colorizer->supports( opt ) )
                continue;
            auto key = std::string( "colorizer." ) + depth_colorizer->get_option_name( opt );
            if( ! cfg.contains( key.c_str() ) )
                continue;
            try
            {
                float value = cfg.get( key.c_str() );
                auto range = depth_colorizer->get_option_range( opt );
                if( value >= range.min && value <= range.max )
                    depth_colorizer->set_option( opt, value );
            }
            catch( ... )
            {
            }
        }

        std::stringstream ss;
        ss << "##" << dev.get_info(RS2_CAMERA_INFO_NAME)
            << "/" << s->get_info(RS2_CAMERA_INFO_NAME)
            << "/" << (long long)this;

        if (s->supports(RS2_CAMERA_INFO_PHYSICAL_PORT) && dev.supports(RS2_CAMERA_INFO_PRODUCT_LINE))
        {
            std::string product = dev.get_info(RS2_CAMERA_INFO_PRODUCT_LINE);
            std::string id = s->get_info(RS2_CAMERA_INFO_PHYSICAL_PORT);

            bool has_metadata = !rs2::metadata_helper::instance().can_support_metadata(product)
                || rs2::metadata_helper::instance().is_enabled(id);
            static bool showed_metadata_prompt = false;

            if (!has_metadata && !showed_metadata_prompt)
            {
                auto n = std::make_shared<metadata_warning_model>();
                viewer.not_model->add_notification(n);
                showed_metadata_prompt = true;
            }
        }

        try
        {
            auto sensor_profiles = s->get_stream_profiles();
            reverse(begin(sensor_profiles), end(sensor_profiles));
            std::map<int, rs2_format> def_format{ {0, RS2_FORMAT_ANY} };
            auto default_resolution = std::make_pair(1280, 720);
            auto default_fps = 30;
            std::map<int, int> def_fps_per_stream;   // per-stream default-profile FPS (by unique_id)
            std::map<rs2_stream, std::pair<int, int>> def_res_per_stream;   // seeds the split resolution UI
            for (auto&& profile : sensor_profiles)
            {
                std::stringstream res;
                if (auto vid_prof = profile.as<video_stream_profile>())
                {
                    if (profile.is_default())
                    {
                        default_resolution = std::pair<int, int>(vid_prof.width(), vid_prof.height());
                        def_res_per_stream[profile.stream_type()] = default_resolution;
                        default_fps = profile.fps();

                        if (is_rgb_camera)
                        {
                            auto intrinsics = vid_prof.get_intrinsics();
                            if (intrinsics.model == RS2_DISTORTION_INVERSE_BROWN_CONRADY
                                && (std::abs(intrinsics.coeffs[0]) > std::numeric_limits< float >::epsilon() ||
                                    std::abs(intrinsics.coeffs[1]) > std::numeric_limits< float >::epsilon() ||
                                    std::abs(intrinsics.coeffs[2]) > std::numeric_limits< float >::epsilon() ||
                                    std::abs(intrinsics.coeffs[3]) > std::numeric_limits< float >::epsilon() ||
                                    std::abs(intrinsics.coeffs[4]) > std::numeric_limits< float >::epsilon()))
                            {
                                uvmapping_calib_full = true;
                            }
                        }
                    }
                    
                    if (!hide_resolutions(profile))
                    {
                        res << vid_prof.width() << " x " << vid_prof.height();
                        push_back_if_not_exists(res_values, std::pair<int, int>(vid_prof.width(), vid_prof.height()));
                        push_back_if_not_exists(resolutions, res.str());
                        push_back_if_not_exists(resolutions_per_stream[profile.stream_type()], std::pair<int, int>(vid_prof.width(), vid_prof.height()));
                    }
                }

                std::stringstream fps;
                fps << profile.fps();
                push_back_if_not_exists(fps_values_per_stream[profile.unique_id()], profile.fps());
                push_back_if_not_exists(shared_fps_values, profile.fps());
                push_back_if_not_exists(fpses_per_stream[profile.unique_id()], fps.str());
                push_back_if_not_exists(shared_fpses, fps.str());
                stream_display_names[profile.unique_id()] = viewer_stream_name( profile.stream_name() );

                std::string format = rs2_format_to_string(profile.format());

                push_back_if_not_exists(formats[profile.unique_id()], format);
                push_back_if_not_exists(format_values[profile.unique_id()], profile.format());

                if (profile.is_default())
                {
                    stream_enabled[profile.unique_id()] = true;
                    def_format[profile.unique_id()] = profile.format();
                    def_fps_per_stream[profile.unique_id()] = profile.fps();
                }

                profiles.push_back(profile);
            }
            auto any_stream_enabled = std::any_of(std::begin(stream_enabled), std::end(stream_enabled), [](const std::pair<int, bool>& p) { return p.second; });
            if (!any_stream_enabled)
            {
                if (sensor_profiles.size() > 0)
                    stream_enabled[sensor_profiles.rbegin()->unique_id()] = true;
            }

            for (auto&& fps_list : fps_values_per_stream)
            {
                sort_together(fps_list.second, fpses_per_stream[fps_list.first]);
            }
            sort_together(shared_fps_values, shared_fpses);
            for (auto&& res_list : resolutions_per_stream)
            {
                sort_resolutions(res_list.second);
            }
            sort_together(res_values, resolutions);

            // Compute common FPS once and reuse it for mode decision and shared default (video streams)
            auto common_fps = get_common_fps();
            show_single_fps_list = !common_fps.empty() && !res_values.empty() && !perception;  // each Perception stream has its own FPS

            int selection_index{};

            if (!show_single_fps_list)
            {
                // Each stream gets its own FPS selection. Prefer the stream's own default-profile FPS.
                // Assign for every stream so all land on a valid profile.
                for (const auto& fps_array : fps_values_per_stream)
                {
                    if (fps_array.second.empty())
                        continue;
                    auto def_it = def_fps_per_stream.find(fps_array.first);
                    int stream_default = (def_it != def_fps_per_stream.end()) ? def_it->second : default_fps;
                    get_default_selection_index(fps_array.second, stream_default, &selection_index);
                    ui.selected_fps_id[fps_array.first] = selection_index;
                }
            }
            else
            {
                // The single shared FPS is applied to all streams, so the default must be a
                // value every stream supports. Prefer default_fps when it's common; otherwise
                // fall back to the highest common FPS (the union's min/max may not be common -
                // e.g. motion's union {100,200,400} where only 200 is common).
                int desired = default_fps;
                if (std::find(common_fps.begin(), common_fps.end(), default_fps) == common_fps.end())
                    desired = *std::max_element(common_fps.begin(), common_fps.end());
                if (get_default_selection_index(shared_fps_values, desired, &selection_index))
                    ui.selected_shared_fps_id = selection_index;
            }

            for (auto const & format_array : format_values)
            {
                int id = format_array.first;
                auto const & fmts = format_array.second;
                if (get_default_selection_index(fmts, def_format[id], &selection_index))
                    ui.selected_format_id[id] = selection_index;
                else  // No default profile: take the first format the stream offers at its selected FPS
                {
                    int fps = show_single_fps_list ? shared_fps_values[ui.selected_shared_fps_id] : fps_values_per_stream[id][ui.selected_fps_id[id]];
                    auto it = std::find_if(fmts.begin(), fmts.end(), [&](rs2_format f) {
                        return std::any_of(profiles.begin(), profiles.end(), [&](const stream_profile& p)
                                           { return p.unique_id() == id && p.fps() == fps && p.format() == f; }); });
                    if (it != fmts.end())
                        ui.selected_format_id[id] = int(it - fmts.begin());
                }
            }

            if (perception)
                for (auto const & f : formats)
                    keep_offered_pair(f.first, false);

            if (is_multiple_resolutions_supported())
            {
                ui.is_multiple_resolutions = true;
                for (auto res_array : resolutions_per_stream)
                {
                    auto def = def_res_per_stream.find(res_array.first);
                    ui.selected_stream_to_res[res_array.first] = def != def_res_per_stream.end() ? def->second : default_resolution;
                }
            }
            else
            {
                get_default_selection_index(res_values, default_resolution, &selection_index);
                ui.selected_res_id = selection_index;
            }

            if (ui.is_multiple_resolutions)
            {
                apply_decimation_resolution_defaults();
                for (auto it = ui.selected_stream_to_res.begin(); it != ui.selected_stream_to_res.end(); ++it)
                {
                    if (!is_selected_combination_supported())
                    {
                        auto cur_stream = it->first;
                        auto resolutions_for_current_stream = resolutions_per_stream[cur_stream];
                        if (resolutions_for_current_stream.size() == 0)
                            throw std::runtime_error("Multiple Resolution Issue, please check your requested resolution");

                        auto res_it = resolutions_for_current_stream.end() - 1;
                        ui.selected_stream_to_res[cur_stream] = *res_it;

                        // Walk this stream down to a resolution the combination resolves at. The
                        // selection must be updated each step - it is what the check above reads.
                        while (res_it != resolutions_for_current_stream.begin() && !is_selected_combination_supported())
                        {
                            --res_it;
                            ui.selected_stream_to_res[cur_stream] = *res_it;
                        }
                    }
                }
            }
            else
            {
                while (ui.selected_res_id >= 0 && !is_selected_combination_supported())
                    ui.selected_res_id--;
            }
            last_valid_ui = ui;
        }
        catch (const error& e)
        {
            error_message = error_to_string(e);
        }
        _opt_base_label = ss.str();
        populate_options(_opt_base_label.c_str(), &_options_invalidated, error_message);
    }

    std::shared_ptr< atomic_objects_in_frame > subdevice_model::overlay_objects() const
    {
        if( dev_model )
            if( auto device_objects = dev_model->get_detected_objects() )
                return device_objects;
        return detected_objects;
    }

    subdevice_model::~subdevice_model()
    {
        // cancel() drops any not-yet-started save job for this subdevice. If the
        // worker has already dequeued and is running our lambda, cancel is a no-op —
        // but that's safe because the lambda intentionally captures only shared_ptrs
        // to the processing blocks (by value), never `this`. So `subdevice_model`'s
        // dtor doesn't need to wait for the worker; the in-flight save will finish on
        // its own without dereferencing any member of *this.
        config_save_worker::instance().cancel( this );
        _destructing = true;
        try
        {
            wait_for_stop();
        }
        catch( ... )
        {
        }
        try
        {
            s->on_options_changed( []( const options_list & list ) {} );
        }
        catch( ... )
        {
        }
    }

    void subdevice_model::repopulate_options()
    {
        std::string error_message;
        populate_options(_opt_base_label.c_str(), &_options_invalidated, error_message);
    }

    bool subdevice_model::is_post_processing_enabled_in_config_file() const
    {
        bool is_enabled = false;

        std::string device_name(dev.get_info(RS2_CAMERA_INFO_NAME));
        std::string sensor_name(s->get_info(RS2_CAMERA_INFO_NAME));

        std::stringstream ss;
        ss << configurations::viewer::post_processing
            << "." << device_name
            << "." << sensor_name;
        auto key = ss.str();

        if (config_file::instance().contains(key.c_str()))
        {
            is_enabled = config_file::instance().get(key.c_str());
        }
        return is_enabled;
    }

    void subdevice_model::sort_resolutions(std::vector<std::pair<int, int>>& resolutions) const
    {
        std::sort(resolutions.begin(), resolutions.end(),
            [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                if (a.first != b.first)
                    return (a.first < b.first);
                return (a.second <= b.second);
            });
    }

    // Returns the FPS values supported by every (non-empty) stream of this subdevice - the
    // intersection of the per-stream FPS lists. e.g. depth/IR expose {90,30,25,20,15,5} and a
    // color stream exposes {30,25,20,15} -> common {30,25,20,15}; accel {100,200} and gyro
    // {200,400} -> common {200}. Empty when the streams share no rate (per-stream FPS needed).
    std::vector<int> subdevice_model::get_common_fps() const
    {
        std::vector<int> common;
        bool first = true;
        for (auto&& kvp : fps_values_per_stream)
        {
            const auto& fps_group = kvp.second;
            if (fps_group.empty())
                continue;

            if (first)
            {
                common = fps_group;
                first = false;
                continue;
            }

            // keep only the values from common that also appear in this stream's list
            std::vector<int> updated;
            for (auto fps : common)
            {
                if (std::find(fps_group.begin(), fps_group.end(), fps) != fps_group.end())
                    updated.push_back(fps);
            }
            common = updated;
        }
        return common;
    }

    // A single shared FPS list can be presented only if all the streams share at least one
    // common FPS value. We intersect the per-stream lists rather than testing a single value:
    // the old check compared only one stream's extreme value (e.g. 90 or 5), which the others
    // lack, and wrongly concluded there was no common FPS.
    bool subdevice_model::is_there_common_fps()
    {
        return !get_common_fps().empty();
    }

    bool subdevice_model::draw_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1)
    {
        bool res = false;

        // Draw combo-box with all resolution options for this device
        auto res_chars = get_string_pointers(resolutions);
        if (res_chars.size() > 0)
        {
            ImGui::Text("Resolution:");
            streaming_tooltip();
            ImGui::SameLine(); ImGui::SetCursorPosX(col1);

            label = rsutils::string::from() << "##" << dev.get_info(RS2_CAMERA_INFO_NAME)
                << s->get_info(RS2_CAMERA_INFO_NAME) << " resolution";

            if (!allow_change_resolution_while_streaming && streaming)
            {
                ImGui::Text("%s", res_chars[ui.selected_res_id]);
                streaming_tooltip();
            }
            else
            {
                ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25 ); // Set the width for the combo box itself with a 25 buffer 
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                auto tmp_selected_res_id = ui.selected_res_id;
                if (RsImGui::CustomComboBox(label.c_str(), &tmp_selected_res_id, res_chars.data(),
                    static_cast<int>(res_chars.size())))
                {
                    res = true;
                    _options_invalidated = true;

                    ui.selected_res_id = tmp_selected_res_id;

                }
                ImGui::PopStyleColor();
                ImGui::PopItemWidth();
            }
            ImGui::SetCursorPosX(col0);
        }
        return res;
    }

    bool subdevice_model::draw_fps(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1)
    {
        bool res = false;
        // FPS
        if (show_single_fps_list)
        {
            auto fps_chars = get_string_pointers(shared_fpses);
            ImGui::Text("Frame Rate (FPS):");
            streaming_tooltip();
            ImGui::SameLine(); ImGui::SetCursorPosX(col1);

            label = rsutils::string::from()
                << "##" << dev.get_info(RS2_CAMERA_INFO_NAME) << s->get_info(RS2_CAMERA_INFO_NAME) << " fps";

            if (!allow_change_fps_while_streaming && streaming)
            {
                ImGui::Text("%s", fps_chars[ui.selected_shared_fps_id]);
                streaming_tooltip();
            }
            else
            {
                ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25); // Set the width for the combo box itself with a 25 buffer 
                ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                if (RsImGui::CustomComboBox(label.c_str(), &ui.selected_shared_fps_id, fps_chars.data(),
                    static_cast<int>(fps_chars.size())))
                {
                    res = true;
                }
                ImGui::PopStyleColor();
                ImGui::PopItemWidth();
            }

            ImGui::SetCursorPosX(col0);
        }
        return res;
    }

    bool subdevice_model::draw_streams_and_formats(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1)
    {
        bool res = false;

        if (!streaming && !perception)
        {
            ImGui::Text("Available Streams:");
        }

        // Draw combo-box with all format options for current device
        for (auto&& f : formats)
        {
            // Format
            if (f.second.size() == 0 || (_body_uid >= 0 && f.first != _body_uid))
                continue;

            auto formats_chars = get_string_pointers(f.second);
            const bool beta = is_beta_stream(stream_type_of(f.first));
            const bool live_toggle = streaming && incremental_streams;
            if (_body_uid < 0 && (!streaming || stream_enabled[f.first] || live_toggle))
            {
                if (streaming && !live_toggle)
                {
                    label = rsutils::string::from()
                        << stream_display_names[f.first] << (show_single_fps_list ? "" : " stream:");
                    ImGui::Text("%s", label.c_str());
                    streaming_tooltip();
                }
                else
                {
                    auto tmp = stream_enabled;
                    label = rsutils::string::from() << stream_display_names[f.first] << "##" << f.first;
                    // Grey out streams invalid in the current D401 GMSL mode (see is_stream_mode_locked).
                    // Cannot select the aligned depth stream when its is off
                    const bool aligned_off = is_aligned_depth_stream_off(f.first);
                    if (aligned_off && stream_enabled[f.first])
                    {
                        stream_enabled[f.first] = false;
                        res = true;
                    }
                    const bool mode_locked = is_stream_mode_locked(f.first) || aligned_off;
                    if (mode_locked) ImGui::BeginDisabled();
                    bool toggled;
                    if (perception)  // the stream's own section draws the toggle
                    {
                        toggled = clicked_stream == f.first;
                        if (toggled)
                        {
                            clicked_stream = -1;
                            stream_enabled[f.first] = !stream_enabled[f.first];
                        }
                    }
                    else
                        toggled = ImGui::Checkbox(label.c_str(), &stream_enabled[f.first]);
                    // Exclusive streams run one at a time: ticking one unticks the others, like radio buttons
                    if (toggled && stream_enabled[f.first] && exclusive_streams.count(stream_type_of(f.first)))
                        for (auto& kv : stream_enabled)
                            if (kv.first != f.first && exclusive_streams.count(stream_type_of(kv.first)))
                                kv.second = false;
                    if (toggled && live_toggle)
                    {
                        auto const uid = f.first;
                        try
                        {
                            if (stream_enabled[uid])
                            {
                                close_unticked();
                                auto const selected = get_selected_profiles(false);
                                auto const it = std::find_if(selected.begin(), selected.end(), [uid](const stream_profile& p) { return p.unique_id() == uid; });
                                if (it == selected.end())
                                    throw std::runtime_error("Selected value is not supported");
                                // Closing a sensor's last stream closes the sensor, so the new one starts it again
                                if (s->get_active_streams().empty())
                                    play({ *it }, viewer, dev_model->dev_syncer);
                                else
                                    s->open(*it);
                                viewer.begin_stream(shared_from_this(), *it);
                            }
                            else if (std::none_of(stream_enabled.begin(), stream_enabled.end(), [](const std::pair<const int, bool>& kv) { return kv.second; }))
                                stop_requested = true;  // the sensor's Stop code turns it off
                            else
                                close_unticked();
                        }
                        catch (const std::exception& e)
                        {
                            error_message = e.what();
                            stream_enabled[uid] = !stream_enabled[uid];
                            if (s->get_active_streams().empty())
                                stop_requested = true;
                        }
                    }
                    else if (toggled)
                    {
                        prev_stream_enabled = tmp;
                        res = true;

                        if (stream_enabled[f.first])
                        {
                            // D401 GMSL streams one mode at a time; reconcile the other streams.
                            if( is_dual_color_subdevice() )
                                enforce_dual_color_ir_exclusion(f.first);

                            // Find the stream type for this unique_id
                            rs2_stream stream_type = RS2_STREAM_ANY;
                            for (auto& p : profiles)
                            {
                                if (p.unique_id() == f.first)
                                {
                                    stream_type = p.stream_type();
                                    break;
                                }
                            }

                            // If the currently selected resolution is not valid for the newly
                            // enabled stream, auto-select the first resolution that is
                            if (stream_type != RS2_STREAM_ANY)
                            {
                                auto it = resolutions_per_stream.find(stream_type);
                                if (it != resolutions_per_stream.end() && !it->second.empty())
                                {
                                    auto& valid_res = it->second;
                                    auto current_res = res_values[ui.selected_res_id];
                                    bool valid = std::any_of(valid_res.begin(), valid_res.end(),
                                        [&](const std::pair<int, int>& r) { return r == current_res; });
                                    if (!valid)
                                        select_resolution(valid_res[0].first, valid_res[0].second);
                                }
                            }
                        }
                    }
                    if (mode_locked) ImGui::EndDisabled();
                }
                if (beta && ! perception)
                    draw_beta_badge();
            }
            if (perception && _body_uid < 0)
                continue;  // the stream's section draws the rest

            if (stream_enabled[f.first] || _body_uid >= 0)
            {
                if (show_single_fps_list)
                {
                    ImGui::SameLine();
                    // A long stream name (plus the BETA badge) can run past the column; the combo then starts after it
                    if (ImGui::GetCursorPosX() < col1)
                        ImGui::SetCursorPosX(col1);
                }

                label = rsutils::string::from()
                    << "##" << dev.get_info(RS2_CAMERA_INFO_NAME) << s->get_info(RS2_CAMERA_INFO_NAME) << " "
                    << f.first << " format";

                if (!show_single_fps_list)
                {
                    ImGui::Text("Format:");
                    streaming_tooltip();
                    ImGui::SameLine(); ImGui::SetCursorPosX(col1);
                }

                if (streaming)
                {
                    ImGui::Text("%s", formats_chars[ui.selected_format_id[f.first]]);
                    streaming_tooltip();
                }
                else
                {
                    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25); // Set the width for the combo box itself with a 25 buffer 
                    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                    if (RsImGui::CustomComboBox(label.c_str(), &ui.selected_format_id[f.first], formats_chars.data(),
                        static_cast<int>(formats_chars.size())))
                    {
                        // Setting Color 0 to an ISP format (non-RGB8) can't pair with raw Color 1; reconcile.
                        if (is_dual_color_subdevice() && stream_enabled.count(f.first) && stream_enabled.at(f.first))
                            enforce_dual_color_ir_exclusion(f.first);
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopItemWidth();
                }
                ImGui::SetCursorPosX(col0);
                // FPS
                // Draw combo-box with all FPS options for this device
                if (!show_single_fps_list && !fpses_per_stream[f.first].empty() && (stream_enabled[f.first] || _body_uid >= 0))
                {
                    auto fps_chars = get_string_pointers(fpses_per_stream[f.first]);
                    ImGui::Text("Frame Rate (FPS):");
                    streaming_tooltip();
                    ImGui::SameLine(); ImGui::SetCursorPosX(col1);

                    label = rsutils::string::from() << "##" << s->get_info(RS2_CAMERA_INFO_NAME)
                        << s->get_info(RS2_CAMERA_INFO_NAME) << f.first << " fps";

                    if (streaming)
                    {
                        ImGui::Text("%s", fps_chars[ui.selected_fps_id[f.first]]);
                        streaming_tooltip();
                    }
                    else
                    {
                        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25); // Set the width for the combo box itself with a 25 buffer 
                        ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                        RsImGui::CustomComboBox(label.c_str(), &ui.selected_fps_id[f.first], fps_chars.data(),
                            static_cast<int>(fps_chars.size()));
                        ImGui::PopStyleColor();
                        ImGui::PopItemWidth();
                    }
                    ImGui::SetCursorPosX(col0);
                }
            }
        }

        return res;
    }

    void subdevice_model::draw_stream_toggle( int uid, std::string const & title, ImVec2 pos, float windows_width, ux_window & window )
    {
        bool const enabled = stream_enabled[uid];
        char const * const blocker = streaming && ! enabled ? dev_model->stream_blocker( *this, uid ) : nullptr;
        bool const locked = ( streaming && ! incremental_streams ) || blocker;  // no stream can join a running sensor
        RsImGui_ScopePushFont( window.get_font() );
        if( is_beta_stream( stream_type_of( uid ) ) )
        {
            ImGui::SetCursorPos( { pos.x + ImGui::GetTreeNodeToLabelSpacing() + ImGui::CalcTextSize( title.c_str() ).x
                                       + ImGui::GetStyle().ItemSpacing.x,
                                   pos.y } );
            draw_beta_badge( false );   // placed after the title above
        }
        ImGui::SetCursorPos( { windows_width - 42, pos.y - 3 } );
        if( locked )
            ImGui::BeginDisabled();
        {
            RsImGui_ScopePushStyleColor( ImGuiCol_Button, sensor_bg );
            RsImGui_ScopePushStyleColor( ImGuiCol_ButtonHovered, sensor_bg );
            RsImGui_ScopePushStyleColor( ImGuiCol_ButtonActive, sensor_bg );
            RsImGui_ScopePushStyleColor( ImGuiCol_Text, enabled ? light_blue : redish );
            RsImGui_ScopePushStyleColor( ImGuiCol_TextSelectedBg, ( enabled ? light_blue : redish ) + 0.1f );
            std::string const label = rsutils::string::from()
                << " " << ( enabled ? textual_icons::toggle_on : textual_icons::toggle_off ) << "##" << uid << "," << s->get_info( RS2_CAMERA_INFO_NAME );
            if( ImGui::Button( label.c_str(), { window.get_font_size() * 2.f, window.get_font_size() * 1.5f } ) )
                clicked_stream = uid;
        }
        if( locked )
            ImGui::EndDisabled();
        if( blocker && ImGui::IsItemHovered( ImGuiHoveredFlags_AllowWhenDisabled ) )
            RsImGui::CustomTooltip( "%s", blocker );
    }

    // A Perception stream opens the first profile of its format and rate, or the one of the picked resolution when
    // that rate has it
    stream_profile const * subdevice_model::pick_perception_profile( int uid )
    {
        auto const format = format_values[uid][ui.selected_format_id[uid]];
        auto const fps = fps_values_per_stream[uid][ui.selected_fps_id[uid]];
        auto const wanted = ui.selected_stream_to_res.find( stream_type_of( uid ) );
        stream_profile const * first = nullptr;
        for( auto const & p : profiles )
        {
            if( p.unique_id() != uid || p.fps() != fps || p.format() != format )
                continue;
            if( ! first )
                first = &p;
            auto const v = p.as< video_stream_profile >();
            if( v && wanted != ui.selected_stream_to_res.end() && std::make_pair( v.width(), v.height() ) == wanted->second )
                return &p;
        }
        return first;
    }

    // The resolution of a Perception stream, then its format and rate through the stream selection code
    void subdevice_model::draw_stream_body( int uid, control_draw_context & ctx )
    {
        float const col0 = ImGui::GetCursorPosX();
        float const col1 = col0 + 8.5f * ImGui::GetFontSize();
        auto const streaming_tooltip = [&]
        {
            if( ! allow_change_resolution_while_streaming && streaming && ImGui::IsItemHovered() )
                RsImGui::CustomTooltip( "Can't modify while streaming" );
        };
        auto const type = stream_type_of( uid );
        auto const & stream_res = resolutions_per_stream[type];
        // Object Detection is a detection list: its host-side buffer shape is no resolution
        if( type != RS2_STREAM_OBJECT_DETECTION && ! stream_res.empty() )
        {
            std::vector< std::string > names;
            for( auto const & r : stream_res )
                names.push_back( std::to_string( r.first ) + " x " + std::to_string( r.second ) );
            int res_id = 0;
            if( auto const * pick = pick_perception_profile( uid ) )
                if( auto const shown = pick->as< video_stream_profile >() )
                    res_id = (int)( std::find( stream_res.begin(), stream_res.end(), std::make_pair( shown.width(), shown.height() ) ) - stream_res.begin() ) % (int)names.size();
            ImGui::Text( "Resolution:" );
            streaming_tooltip();
            ImGui::SameLine();
            ImGui::SetCursorPosX( col1 );
            if( ! allow_change_resolution_while_streaming && streaming )
                ImGui::Text( "%s", names[res_id].c_str() );
            else
            {
                auto const res_chars = get_string_pointers( names );
                ImGui::PushItemWidth( ImGui::GetContentRegionAvail().x - 25 );
                ImGui::PushStyleColor( ImGuiCol_TextSelectedBg, { 1, 1, 1, 1 } );
                std::string const label = rsutils::string::from() << "##" << s->get_info( RS2_CAMERA_INFO_NAME ) << uid << " resolution";
                if( RsImGui::CustomComboBox( label.c_str(), &res_id, res_chars.data(), (int)res_chars.size() ) )
                {
                    // The current rate may not offer it: move to the first rate that does
                    ui.selected_stream_to_res[type] = stream_res[res_id];
                    bool offered = false;
                    if( auto const * picked = pick_perception_profile( uid ) )
                        if( auto const v = picked->as< video_stream_profile >() )
                            offered = std::make_pair( v.width(), v.height() ) == stream_res[res_id];
                    if( ! offered )
                        for( auto const & p : profiles )
                            if( auto const v = p.as< video_stream_profile >() )
                                if( p.unique_id() == uid && p.format() == format_values[uid][ui.selected_format_id[uid]]
                                    && std::make_pair( v.width(), v.height() ) == stream_res[res_id] )
                                {
                                    auto const & fpses = fps_values_per_stream[uid];
                                    ui.selected_fps_id[uid] = (int)( std::find( fpses.begin(), fpses.end(), p.fps() ) - fpses.begin() );
                                    break;
                                }
                }
                ImGui::PopStyleColor();
                ImGui::PopItemWidth();
            }
            ImGui::SetCursorPosX( col0 );
        }
        struct body_reset { int & uid; ~body_reset() { uid = -1; } } reset{ _body_uid };
        _body_uid = uid;
        std::string label;
        int const format_before = ui.selected_format_id[uid];
        draw_streams_and_formats( ctx.error_message, label, streaming_tooltip, col0, col1 );
        keep_offered_pair( uid, ui.selected_format_id[uid] != format_before );
    }

    int subdevice_model::get_res_id_in_resolutions_array(const std::vector<const char*>& res_chars, const std::pair<int, int>& res) const
    {
        int id = -1;
        std::stringstream ss;
        ss << res.first << "x" << res.second;
        for (int i = 0; i < res_chars.size(); ++i)
        {
            auto cur_res = std::string(res_chars[i]);
            if (cur_res == ss.str())
            {
                id = i;
                break;
            }
        }
        if (id == -1)
            throw std::runtime_error("Multiple Resolution Issue, please check the requested resolution");

        return id;
    }

    std::pair<int, int> subdevice_model::get_resolution_from_res_chars_id(const std::vector<const char*>& res_chars, int id_in_res_chars) const
    {
        std::string res_str = res_chars[id_in_res_chars];
        std::pair<int, int> res;
        auto width_str = res_str.substr(0, res_str.find('x'));
        auto height_str = res_str.substr(res_str.find('x') + 1, res_str.size());
        res.first = std::atoi(width_str.c_str());
        res.second = std::atoi(height_str.c_str());

        return res;
    }

    // Embedded decimation mandates a fixed depth+IR (and color, when dual-color) pairing:
    // depth 640x360 with IR/color 1280x720. Returns {0,0} for streams with no such mandate.
    static std::pair<int, int> decimation_mandated_res(rs2_stream stream)
    {
        switch (stream)
        {
        case RS2_STREAM_DEPTH:    return { 640, 360 };
        case RS2_STREAM_INFRARED: return { 1280, 720 };
        case RS2_STREAM_COLOR:    return { 1280, 720 };
        default:                  return { 0, 0 };
        }
    }

    bool subdevice_model::decimation_restricts_stream(rs2_stream stream) const
    {
        // D585S (PID 0B6B): FW-side decimation kicks in only when depth is 640x360,
        // so depth is free and IR/color are pinned only in that specific case.
        if (is_d585s())
        {
            if (stream == RS2_STREAM_DEPTH) return false;
            auto it = ui.selected_stream_to_res.find(RS2_STREAM_DEPTH);
            return it != ui.selected_stream_to_res.end()
                && it->second == decimation_mandated_res(RS2_STREAM_DEPTH);
        }
        // Other D500 with the user-toggle decimation on: FW mandates depth 640x360 + IR/color 1280x720.
        return is_decimation_enabled();
    }

    bool subdevice_model::draw_resolutions_combo_box_multiple_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1,
        rs2_stream stream_type)
    {
        bool res = false;

        auto res_pairs = resolutions_per_stream[stream_type];
        // Constrain the combo to the single decimation-mandated resolution when the
        // FW will not accept anything else (see decimation_restricts_stream for the
        // per-SKU rule). Also snap the current selection to that value so a construction-
        // time or refresh path that seeded a different one can't leave
        // get_res_id_in_resolutions_array looking up a value the combo no longer offers.
        auto mandated = decimation_mandated_res(stream_type);
        if (mandated.first != 0 && mandated.second != 0
            && decimation_restricts_stream(stream_type)
            && std::find(res_pairs.begin(), res_pairs.end(), mandated) != res_pairs.end())
        {
            res_pairs = { mandated };
            ui.selected_stream_to_res[stream_type] = mandated;
        }
        std::vector<std::string> resolutions_str;
        for (int i = 0; i < res_pairs.size(); ++i)
        {
            std::stringstream ss;
            ss << res_pairs[i].first << "x" << res_pairs[i].second;
            resolutions_str.push_back(ss.str());
        }

        auto res_chars = get_string_pointers(resolutions_str);

        std::map<const char*, std::pair<int, std::pair<int, int>>> res_char_to_id_and_res;
        for (int i = 0; i < res_chars.size(); ++i)
        {
            res_char_to_id_and_res[res_chars[i]] = std::make_pair(i, res_pairs[i]);
        }
        
        if (res_chars.size() > 0)
        {
            if (!(streaming && !streaming_map[stream_type]))
            {
                // resolution
                // Draw combo-box with all resolution options for this stream type
                ImGui::Text("Resolution:");
                streaming_tooltip();
                ImGui::SameLine(); ImGui::SetCursorPosX(col1);

                label = rsutils::string::from() << "##" << dev.get_info(RS2_CAMERA_INFO_NAME)
                    << s->get_info(RS2_CAMERA_INFO_NAME) << " resolution for " << rs2_stream_to_string(stream_type);

                int id_in_res_chars = get_res_id_in_resolutions_array(res_chars, ui.selected_stream_to_res[stream_type]);
                if (!allow_change_resolution_while_streaming && streaming)
                {
                    ImGui::Text("%s", res_chars[id_in_res_chars]);
                    streaming_tooltip();
                }
                else
                {
                    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25); // Set the width for the combo box itself with a 25 buffer 
                    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                    auto tmp_selected_res = ui.selected_stream_to_res[stream_type];

                    if (RsImGui::CustomComboBox(label.c_str(), &id_in_res_chars, res_chars.data(),
                        static_cast<int>(res_chars.size())))
                    {
                        res = true;
                        _options_invalidated = true;
                        
                        ui.selected_stream_to_res[stream_type] = get_resolution_from_res_chars_id(res_chars, id_in_res_chars);

                    }
                    ImGui::PopStyleColor();
                    ImGui::PopItemWidth();
                }
            }
            ImGui::SetCursorPosX(col0);
        }

        
        return res;
    }

    bool subdevice_model::draw_formats_combo_box_multiple_resolutions(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, 
        float col0, float col1, rs2_stream stream_type)
    {
        bool res = false;

        for (auto&& f : formats)
        {
            if (f.second.size() == 0)
                continue;

            // Color has a section of its own; any other non-Z16 stream is listed with IR, or with depth when IR shares its resolution
            rs2_stream section = stream_type_of(f.first) == RS2_STREAM_COLOR ? RS2_STREAM_COLOR
                               : f.second[0] == std::string("Z16") || ir_shares_depth_resolution() ? RS2_STREAM_DEPTH
                                                                                                   : RS2_STREAM_INFRARED;
            if (section != stream_type)
                continue;

            auto formats_chars = get_string_pointers(f.second);
            const bool beta = is_beta_stream(stream_type_of(f.first));
            if (!streaming || (streaming && stream_enabled[f.first]))
            {
                if (streaming)
                {
                    label = rsutils::string::from()
                        << stream_display_names[f.first] << (show_single_fps_list ? "" : " stream:");
                    ImGui::Text("%s", label.c_str());
                    streaming_tooltip();
                }
                else
                {
                    res = true;
                    auto tmp = stream_enabled;
                    label = rsutils::string::from() << stream_display_names[f.first] << "##" << f.first;
                    // Cannot select the aligned depth stream before its mode is on - and drop it if the mode went off while it was selected
                    const bool aligned_off = is_aligned_depth_stream_off(f.first);
                    if (aligned_off && stream_enabled[f.first])
                    {
                        stream_enabled[f.first] = false;
                        res = true;
                    }
                    const bool mode_locked = is_stream_mode_locked(f.first) || aligned_off;
                    if (mode_locked) ImGui::BeginDisabled();
                    if (ImGui::Checkbox(label.c_str(), &stream_enabled[f.first]))
                    {
                        prev_stream_enabled = tmp;
                        if (is_dual_color_subdevice() && stream_enabled.count(f.first) && stream_enabled.at(f.first))
                            enforce_dual_color_ir_exclusion(f.first);
                    }
                    if (mode_locked) ImGui::EndDisabled();
                }
                if (beta)
                    draw_beta_badge();
            }

            if (stream_enabled[f.first])
            {
                if (show_single_fps_list)
                {
                    ImGui::SameLine();
                    // A long stream name (plus the BETA badge) can run past the column; the combo then starts after it
                    if (ImGui::GetCursorPosX() < col1)
                        ImGui::SetCursorPosX(col1);
                }

                label = rsutils::string::from()
                    << "##" << dev.get_info(RS2_CAMERA_INFO_NAME) << s->get_info(RS2_CAMERA_INFO_NAME) << " "
                    << f.first << " format";

                if (!show_single_fps_list)
                {
                    ImGui::Text("Format:");
                    streaming_tooltip();
                    ImGui::SameLine(); ImGui::SetCursorPosX(col1);
                }

                if (streaming)
                {
                    ImGui::Text("%s", formats_chars[ui.selected_format_id[f.first]]);
                    streaming_tooltip();
                }
                else
                {
                    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x - 25); // Set the width for the combo box itself with a 25 buffer 
                    ImGui::PushStyleColor(ImGuiCol_TextSelectedBg, { 1,1,1,1 });
                    if (RsImGui::CustomComboBox(label.c_str(), &ui.selected_format_id[f.first], formats_chars.data(),
                        static_cast<int>(formats_chars.size())))
                    {
                        // Setting Color 0 to an ISP format (non-RGB8) can't pair with raw Color 1; reconcile.
                        if (is_dual_color_subdevice() && stream_enabled.count(f.first) && stream_enabled.at(f.first))
                            enforce_dual_color_ir_exclusion(f.first);
                    }
                    ImGui::PopStyleColor();
                    ImGui::PopItemWidth();
                }
                ImGui::SetCursorPosX(col0);
            }
        }
        return res;
    }


    bool subdevice_model::draw_res_stream_formats(std::string& error_message, std::string& label, std::function<void()> streaming_tooltip, float col0, float col1)
    {
        bool res = false;

        std::vector<rs2_stream> relevant_streams = { RS2_STREAM_DEPTH };
        if (!ir_shares_depth_resolution())
            relevant_streams.push_back(RS2_STREAM_INFRARED);
        if (has_color_streams())
            relevant_streams.push_back(RS2_STREAM_COLOR);
        for (auto&& stream_type : relevant_streams)
        {
            // resolution
            // Draw combo-box with all resolution options for this stream type
            res |= draw_resolutions_combo_box_multiple_resolutions(error_message, label, streaming_tooltip, col0, col1, stream_type);
            if (stream_type == RS2_STREAM_DEPTH)
                sync_ir_to_depth_resolution();

            if (draw_streams_selector) 
            {
                // stream and formats
                // Draw combo-box with all format options for current stream type
                res |= draw_formats_combo_box_multiple_resolutions(error_message, label, streaming_tooltip, col0, col1, stream_type);
            }
        }

        return res;
    }
    // The function returns true if one of the configuration parameters changed
    bool subdevice_model::draw_stream_selection(std::string& error_message)
    {
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10);
        bool res = false;

        // Outside dual-color, the split resolution UI follows the embedded decimation filter;
        // re-evaluate here so toggling the filter switches modes live.
        refresh_multiple_resolutions_state();

        std::string label = rsutils::string::from()
            << "Stream Selection Columns##" << dev.get_info(RS2_CAMERA_INFO_NAME)
            << s->get_info(RS2_CAMERA_INFO_NAME);

        auto streaming_tooltip = [&]() {
            if ((!allow_change_resolution_while_streaming && streaming)
                && ImGui::IsItemHovered())
                RsImGui::CustomTooltip("Can't modify while streaming");
        };

        auto col0 = ImGui::GetCursorPosX();
        auto col1 = 9.f * (float)config_file::instance().get( configurations::window::font_size );

        if (ui.is_multiple_resolutions)
        {
            if (draw_fps_selector)
            {
                res |= draw_fps(error_message, label, streaming_tooltip, col0, col1);
            }

            if (!streaming)
            {
                ImGui::Text("Available Streams:");
            }

            res |= draw_res_stream_formats(error_message, label, streaming_tooltip, col0, col1);
        }
        else
        {
            if (!perception)
                res |= draw_resolutions(error_message, label, streaming_tooltip, col0, col1);

            if (draw_fps_selector)
            {
                res |= draw_fps(error_message, label, streaming_tooltip, col0, col1);
            }

            if (draw_streams_selector)
            {
                res |= draw_streams_and_formats(error_message, label, streaming_tooltip, col0, col1);
            }
        }

        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5);
        return res;
    }

    bool subdevice_model::is_selected_combination_supported()
    {
        bool enforce_inter_stream_policies = false;
        std::vector<stream_profile> results = get_selected_profiles(enforce_inter_stream_policies);

        if (results.size() == 0)
            return false;
        // Verify that the number of found matches corrseponds to the number of the requested streams
        // TODO - review whether the comparison can be made strict (==)
        return results.size() >= size_t(std::count_if(stream_enabled.begin(), stream_enabled.end(), [](const std::pair<int, bool>& kpv)-> bool { return kpv.second == true; }));
    }

    void subdevice_model::update_ui(std::vector<stream_profile> profiles_vec)
    {
        if (profiles_vec.empty())
            return;
        for (auto& s : stream_enabled)
            s.second = false;
        for (auto& p : profiles_vec)
        {
            stream_enabled[p.unique_id()] = true;

            // update format
            auto format_vec = format_values[p.unique_id()];
            for (int i = 0; i < format_vec.size(); i++)
            {
                if (format_vec[i] == p.format())
                {
                    ui.selected_format_id[p.unique_id()] = i;
                    break;
                }
            }

            // update resolution
            if (!ui.is_multiple_resolutions)
            {
                for (int i = 0; i < res_values.size(); i++)
                {
                    if (auto vid_prof = p.as<video_stream_profile>())
                        if (res_values[i].first == vid_prof.width() && res_values[i].second == vid_prof.height())
                        {
                            ui.selected_res_id = i;
                            break;
                        }
                }
            }
            else
            {
                auto res_vec = resolutions_per_stream[p.stream_type()];
                for (int i = 0; i < res_vec.size(); i++)
                {
                    if (auto vid_prof = p.as<video_stream_profile>())
                        if (res_vec[i].first == vid_prof.width() && res_vec[i].second == vid_prof.height())
                        {
                            ui.selected_stream_to_res[p.stream_type()] = res_vec[i];
                            break;
                        }
                }
            }

            // update fps
            for (int i = 0; i < shared_fps_values.size(); i++)
            {
                if (shared_fps_values[i] == p.fps())
                {
                    ui.selected_shared_fps_id = i;
                    break;
                }
            }
        }
        store_ui_selection(); // prev_stream_enabled differs from stream_enabled only after user changes
    }

    template<typename T, typename V>
    bool subdevice_model::check_profile(stream_profile p, T cond, std::map<V, std::map<int, stream_profile>>& profiles_map,
        std::vector<stream_profile>& results, V key, int num_streams, stream_profile& def_p)
    {
        bool found = false;
        if (auto vid_prof = p.as<video_stream_profile>())
        {
            for (auto& s : stream_enabled)
            {
                // find profiles that have an enabled stream and match the required condition
                if (s.second == true && vid_prof.unique_id() == s.first && cond(vid_prof))
                {
                    profiles_map[key].insert(std::pair<int, stream_profile>(p.unique_id(), p));
                    if (profiles_map[key].size() == num_streams)
                    {
                        results.clear(); // make sure only current profiles are saved
                        for (auto& it : profiles_map[key])
                            results.push_back(it.second);
                        found = true;
                    }
                    else if (results.empty() && num_streams > 1 && profiles_map[key].size() == num_streams - 1)
                    {
                        for (auto& it : profiles_map[key])
                            results.push_back(it.second);
                    }
                }
                else if (!def_p.get() && cond(vid_prof))
                    def_p = p; // in case no matching profile for current stream will be found, we'll use some profile that matches the condition
            }
        }
        return found;
    }


    void subdevice_model::get_sorted_profiles(std::vector<stream_profile>& profiles)
    {
        auto fps = shared_fps_values[ui.selected_shared_fps_id];
        int width = 0;
        int height = 0;
        std::vector<std::pair<int, int>> selected_resolutions;
        if (!ui.is_multiple_resolutions)
        {
            width = res_values[ui.selected_res_id].first;
            height = res_values[ui.selected_res_id].second;
        }
        else
        {
            for (auto it = resolutions_per_stream.begin(); it != resolutions_per_stream.end(); ++it)
            {
                selected_resolutions.push_back(ui.selected_stream_to_res[it->first]);
            }
        }
        std::sort(profiles.begin(), profiles.end(), [&](stream_profile a, stream_profile b) {
            int score_a = 0, score_b = 0;
            if (a.fps() != fps)
                score_a++;
            if (b.fps() != fps)
                score_b++;

            if (a.format() != format_values[a.unique_id()][ui.selected_format_id[a.unique_id()]])
                score_a++;
            if (b.format() != format_values[b.unique_id()][ui.selected_format_id[b.unique_id()]])
                score_b++;

            auto a_vp = a.as<video_stream_profile>();
            auto b_vp = b.as<video_stream_profile>();
            if (!a_vp || !b_vp)
                return score_a < score_b;

            if (!ui.is_multiple_resolutions)
            {
                if (a_vp.width() != width || a_vp.height() != height)
                    score_a++;
                if (b_vp.width() != width || b_vp.height() != height)
                    score_b++;
            }
            else
            {
                bool a_same_res_found = false;
                bool b_same_res_found = false;
                for (int i = 0; i < selected_resolutions.size(); ++i)
                {
                    if (a_vp.width() == selected_resolutions[i].first && a_vp.height() == selected_resolutions[i].second)
                        a_same_res_found = true;
                    if (b_vp.width() == selected_resolutions[i].first && b_vp.height() == selected_resolutions[i].second)
                        b_same_res_found = true;
                }
                if (!a_same_res_found)
                    score_a++;
                if (!b_same_res_found)
                    score_b++;
            }

            // On a tie prefer the frame rate closest to the selected one, then the higher one
            if (score_a != score_b)
                return score_a < score_b;
            auto dist_a = std::abs(a.fps() - fps), dist_b = std::abs(b.fps() - fps);
            return dist_a != dist_b ? dist_a < dist_b : a.fps() > b.fps();
            });
    }

    std::vector<stream_profile> subdevice_model::get_supported_profiles()
    {
        std::vector<stream_profile> results;
        if (!show_single_fps_list || res_values.size() == 0)
            return results;

        int num_streams = 0;
        for (auto& s : stream_enabled)
            if (s.second == true)
                num_streams++;
        stream_profile def_p;
        auto fps = shared_fps_values[ui.selected_shared_fps_id];
        int width = 0;
        int height = 0;
        if (!ui.is_multiple_resolutions)
        {
            width = res_values[ui.selected_res_id].first;
            height = res_values[ui.selected_res_id].second;
        }

        std::vector<stream_profile> sorted_profiles = profiles;

        if (!ui.is_multiple_resolutions && (ui.selected_res_id != last_valid_ui.selected_res_id))
        {
            get_sorted_profiles(sorted_profiles);
            std::map<int, std::map<int, stream_profile>> profiles_by_fps;
            for (auto&& p : sorted_profiles)
            {
                if (check_profile(p, [&](video_stream_profile vsp)
                    { return (vsp.width() == width && vsp.height() == height); },
                    profiles_by_fps, results, p.fps(), num_streams, def_p))
                    break;
            }
        }
        else if (ui.is_multiple_resolutions && (ui.selected_stream_to_res != last_valid_ui.selected_stream_to_res))
        {
            get_sorted_profiles(sorted_profiles);
            std::map<int, std::map<int, stream_profile>> profiles_by_fps;
            for (auto&& p : sorted_profiles)
            {
                if (check_profile(p, [&](video_stream_profile vsp) { return is_selected_resolution(vsp); },
                    profiles_by_fps, results, p.fps(), num_streams, def_p))
                    break;
            }
        }
        else if (ui.selected_shared_fps_id != last_valid_ui.selected_shared_fps_id)
        {
            get_sorted_profiles(sorted_profiles);
            std::map<std::tuple<int, int>, std::map<int, stream_profile>> profiles_by_res;

            for (auto&& p : sorted_profiles)
            {
                if (auto vid_prof = p.as<video_stream_profile>())
                {
                    if (check_profile(p, [&](video_stream_profile vsp) { return (vsp.fps() == fps); },
                        profiles_by_res, results, std::make_tuple(vid_prof.width(), vid_prof.height()), num_streams, def_p))
                        break;
                }
            }
        }
        else if (ui.selected_format_id != last_valid_ui.selected_format_id)
        {
            if (num_streams == 0)
            {
                last_valid_ui = ui;
                return results;
            }
            get_sorted_profiles(sorted_profiles);
            std::vector<stream_profile> matching_profiles;
            std::map<std::tuple<int, int, int>, std::map<int, stream_profile>> profiles_by_fps_res; //fps, width, height
            rs2_format format = RS2_FORMAT_ANY;
            int stream_id = -1;
            // find the stream to which the user made changes
            for (auto& it : ui.selected_format_id)
            {
                if (stream_enabled[it.first])
                {
                    auto last_valid_it = last_valid_ui.selected_format_id.find(it.first);
                    if ((last_valid_it == last_valid_ui.selected_format_id.end() || it.second != last_valid_it->second))
                    {
                        format = format_values[it.first][it.second];
                        stream_id = it.first;
                    }
                }
            }
            // Format change was on a disabled stream only, nothing to match
            if (stream_id == -1)
            {
                last_valid_ui = ui;
                return results;
            }
            for (auto&& p : sorted_profiles)
            {
                if (auto vid_prof = p.as<video_stream_profile>())
                    if (p.unique_id() == stream_id && p.format() == format) // && stream_enabled[stream_id]
                    {
                        profiles_by_fps_res[std::make_tuple(p.fps(), vid_prof.width(), vid_prof.height())].insert(std::pair<int, stream_profile>(p.unique_id(), p));
                        matching_profiles.push_back(p);
                        if (!def_p.get())
                            def_p = p;
                    }
            }
            // take profiles not in matching_profiles with enabled stream and fps+resolution matching some profile in matching_profiles
            for (auto&& p : sorted_profiles)
            {
                if (auto vid_prof = p.as<video_stream_profile>())
                {
                    if (check_profile(p, [&](stream_profile prof) { return (std::find_if(matching_profiles.begin(), matching_profiles.end(), [&](stream_profile sp)
                        { return (stream_id != p.unique_id() && sp.fps() == p.fps() && sp.as<video_stream_profile>().width() == vid_prof.width() &&
                            sp.as<video_stream_profile>().height() == vid_prof.height()); }) != matching_profiles.end()); },
                        profiles_by_fps_res, results, std::make_tuple(p.fps(), vid_prof.width(), vid_prof.height()), num_streams, def_p))
                        break;
                }
            }
        }
        else if (stream_enabled != prev_stream_enabled)
        {
            if (num_streams == 0)
                return results;
            get_sorted_profiles(sorted_profiles);
            std::vector<stream_profile> matching_profiles;
            std::map<rs2_format, std::map<int, stream_profile>> profiles_by_format;

            for (auto&& p : sorted_profiles)
            {
                // first try to find profile from the new stream to match the current configuration
                if (!ui.is_multiple_resolutions)
                {
                    if (check_profile(p, [&](video_stream_profile vid_prof)
                        { return (p.fps() == fps && vid_prof.width() == width && vid_prof.height() == height); },
                        profiles_by_format, results, p.format(), num_streams, def_p))
                        break;
                }
                else
                {
                    if (check_profile(p, [&](video_stream_profile vid_prof) { return p.fps() == fps && is_selected_resolution(vid_prof); },
                        profiles_by_format, results, p.format(), num_streams, def_p))
                        break;
                }
            }
            if (results.size() < num_streams)
            {
                results.clear();
                std::map<std::tuple<int, int, int>, std::map<int, stream_profile>> profiles_by_fps_res;
                for (auto&& p : sorted_profiles)
                {
                    if (auto vid_prof = p.as<video_stream_profile>())
                    {
                        // if no stream with current configuration was found, try to find some configuration to match all enabled streams
                        if (check_profile(p, [&](video_stream_profile vsp) { return true; }, profiles_by_fps_res, results,
                            std::make_tuple(p.fps(), vid_prof.width(), vid_prof.height()), num_streams, def_p))
                            break;
                    }
                }
            }
        }
        if (results.empty())
            results.push_back(def_p);
        update_ui(results);
        return results;
    }

    bool subdevice_model::is_ir_calibration_profile() const
    {
        // checking format
        bool is_cal_format = false;
        // checking that the SKU is D405 - otherwise, this method should return false
        if (dev.supports(RS2_CAMERA_INFO_PRODUCT_ID) && !strcmp(dev.get_info(RS2_CAMERA_INFO_PRODUCT_ID), "0B5B"))
        {
            for (auto it = stream_enabled.begin(); it != stream_enabled.end(); ++it)
            {
                if (it->second)
                {
                    int selected_format_index = -1;
                    if (ui.selected_format_id.count(it->first) > 0)
                        selected_format_index = ui.selected_format_id.at(it->first);

                    if (format_values.count(it->first) > 0 && selected_format_index > -1)
                    {
                        auto formats = format_values.at(it->first);
                        if (formats.size() > selected_format_index)
                        {
                            auto format = formats[selected_format_index];
                            if (format == RS2_FORMAT_Y16)
                            {
                                is_cal_format = true;
                                break;
                            }
                        }
                    }
                }
            }
        }
        return is_cal_format;
    }

    bool subdevice_model::is_dual_color_subdevice() const
    {
        // The color<->IR imager conflict is specific to the D401 GMSL dual-RGB, where the two OV9782
        // imagers each stream mono IR OR Bayer color (never both). Gate strictly on that product id
        // (0xABCC == RS401_GMSL_PID, the same gate d400-device.cpp uses for the whole feature) so
        // this stays a no-op on EVERY other camera -- standard D4xx (color on a separate sensor /
        // single color) never reach the color>=2 check anyway, but the D500 dual-RGB (separate color
        // sensors, 2 colors + stereo on one sensor) would, and it has no such imager conflict.
        // Over USB the D401 enumerates as a D405 (0B5B) and follows the same single-mode rules; a plain
        // D405 has no Color 1, so the check below keeps it out.
        if (!dev.supports(RS2_CAMERA_INFO_PRODUCT_ID))
            return false;
        const std::string pid = dev.get_info(RS2_CAMERA_INFO_PRODUCT_ID);
        if (pid != "ABCC" && pid != "0B5B")   // RS401_GMSL_PID, RS405_PID
            return false;

        // Treat this as a dual-RGB subdevice only when it actually exposes a second color stream
        // (Color 1) alongside the stereo streams. This mirrors exactly what the device registers:
        // raw dual-RGB - and therefore Color 1 - is exposed only on firmware that supports it, so on
        // older firmware there is a single color stream and this returns false (no Color 1, no raw
        // color format, no color<->IR gating). Distinct color stream indices, not profile count, are
        // what separate a real second color stream from the many format/resolution profiles of a
        // single ISP color stream.
        bool has_color0 = false, has_second_color = false, has_stereo = false;
        for (auto&& p : profiles)
        {
            if (p.stream_type() == RS2_STREAM_COLOR)
            {
                if (p.stream_index() == 0) has_color0 = true;
                else                       has_second_color = true;
            }
            else if (p.stream_type() == RS2_STREAM_INFRARED || p.stream_type() == RS2_STREAM_DEPTH)
                has_stereo = true;
        }
        return has_color0 && has_second_color && has_stereo;
    }

    bool subdevice_model::color_uid_is_raw(int unique_id) const
    {
        // Pure format check: is this color stream currently set to RGB8. NOTE this alone does NOT mean
        // "raw mode" - a lone Color 0 RGB8 is ISP color. Raw dual-RGB is decided by dual_rgb_active().
        bool is_color = false;
        for (auto&& p : profiles)
            if (p.unique_id() == unique_id) { is_color = ( p.stream_type() == RS2_STREAM_COLOR ); break; }
        if (!is_color)
            return false;
        auto fit = format_values.find(unique_id);
        auto sit = ui.selected_format_id.find(unique_id);
        if (fit == format_values.end() || sit == ui.selected_format_id.end())
            return false;
        int idx = sit->second;
        if (idx < 0 || idx >= (int)fit->second.size())
            return false;
        return fit->second[idx] == RS2_FORMAT_RGB8;
    }

    rs2_stream subdevice_model::stream_type_of(int unique_id) const
    {
        for (auto&& p : profiles) if (p.unique_id() == unique_id) return p.stream_type();
        return RS2_STREAM_ANY;
    }

    int subdevice_model::stream_index_of(int unique_id) const
    {
        for (auto&& p : profiles) if (p.unique_id() == unique_id) return p.stream_index();
        return 0;
    }

    bool subdevice_model::dual_rgb_active() const
    {
        // Raw dual-RGB is active iff Color 1 (index >= 1) is enabled; a lone Color 0 (even RGB8) is ISP.
        for (auto&& kv : stream_enabled)
            if (kv.second && stream_type_of(kv.first) == RS2_STREAM_COLOR && stream_index_of(kv.first) >= 1)
                return true;
        return false;
    }

    void subdevice_model::enforce_dual_color_ir_exclusion(int changed_unique_id)
    {
        // Caller gates this on is_dual_color_subdevice(). Reconciles the single-mode invariant.
        auto set_format = [this](int uid, rs2_format tgt)
        {
            auto fit = format_values.find(uid);
            if (fit == format_values.end()) return;
            for (int i = 0; i < (int)fit->second.size(); ++i)
                if (fit->second[i] == tgt) { ui.selected_format_id[uid] = i; return; }
        };
        auto is_color = [this](int uid) { return stream_type_of(uid) == RS2_STREAM_COLOR; };
        auto is_ir    = [this](int uid) { return stream_type_of(uid) == RS2_STREAM_INFRARED; };

        rs2_stream ct = stream_type_of(changed_unique_id);
        if (ct != RS2_STREAM_COLOR && ct != RS2_STREAM_INFRARED)
            return;   // depth etc. - no mode effect

        bool changed_on = stream_enabled.count(changed_unique_id) && stream_enabled[changed_unique_id];
        if (!changed_on)
            return;   // disabling a stream never forces another off

        const bool changed_is_color = is_color(changed_unique_id);
        const int  changed_index    = stream_index_of(changed_unique_id);

        if (changed_is_color && changed_index >= 1)
        {
            // Enabling Color 1 -> raw dual-RGB: drop IR and force Color 0 to RGB8 (both pins must be raw).
            for (auto& o : stream_enabled)
            {
                if (o.first == changed_unique_id || !o.second) continue;
                if (is_ir(o.first))                                          o.second = false;
                else if (is_color(o.first) && stream_index_of(o.first) == 0) set_format(o.first, RS2_FORMAT_RGB8);
            }
        }
        else if (is_ir(changed_unique_id))
        {
            // Enabling IR -> ISP/stereo: drop the raw-only Color 1 (Color 0 stays; RGB8 there is now ISP).
            for (auto& o : stream_enabled)
            {
                if (o.first == changed_unique_id || !o.second) continue;
                if (is_color(o.first) && stream_index_of(o.first) >= 1)
                    o.second = false;
            }
        }
        else if (changed_is_color && changed_index == 0 && !color_uid_is_raw(changed_unique_id))
        {
            // Color 0 on an ISP format can't pair with raw Color 1: drop Color 1.
            for (auto& o : stream_enabled)
            {
                if (o.first == changed_unique_id || !o.second) continue;
                if (is_color(o.first) && stream_index_of(o.first) >= 1)
                    o.second = false;
            }
        }
    }

    void subdevice_model::close_unticked()
    {
        std::vector< stream_profile > closing;
        for( auto && p : s->get_active_streams() )
            if( ! stream_enabled[p.unique_id()] )
                closing.push_back( p );
        if( ! closing.empty() )
            s->close( closing );
    }

    bool subdevice_model::is_stream_mode_locked(int unique_id) const
    {
        if (!is_dual_color_subdevice())
            return false;

        const bool raw_active = dual_rgb_active();          // Color 1 enabled => raw dual-RGB
        bool ir_active = false;
        for (auto&& kv : stream_enabled)
        {
            if (kv.second && stream_type_of(kv.first) == RS2_STREAM_INFRARED) { ir_active = true; break; }
        }

        rs2_stream t = stream_type_of(unique_id);
        if (t == RS2_STREAM_INFRARED)
            return raw_active;                              // IR unavailable while raw dual-RGB (Color 1) streams
        if (t == RS2_STREAM_COLOR && stream_index_of(unique_id) >= 1)
            return ir_active;                              // Color 1 (raw) unavailable while IR streams
        return false;                                       // depth and Color 0 work in both modes - never lock
    }

    bool subdevice_model::is_aligned_depth_stream_off(int unique_id) const
    {
        // The aligned stream is the second depth stream; on USB aligned depth replaces the only one
        if( stream_type_of( unique_id ) != RS2_STREAM_DEPTH || stream_index_of( unique_id ) == 0 )
            return false;

        auto it = options_metadata.find( RS2_OPTION_ENABLE_ALIGNED_DEPTH );
        if( it == options_metadata.end() || ! it->second.supported )
            return false;

        return it->second.value_as_float() <= 0.f;
    }

    float subdevice_model::panel_extra_width() const
    {
        return viewer.panel_extra_width();
    }

    bool subdevice_model::is_depth_calibration_profile() const
    {
        // Check if D555 at depth resolution of 1280x800
        std::string dev_name = "";
        if( dev.supports( RS2_CAMERA_INFO_NAME ) )
            dev_name = dev.get_info( RS2_CAMERA_INFO_NAME );

        if( dev_name.find( "D555" ) != std::string::npos )
        {
            // More efficient to check resolution before format
            if( ui.selected_res_id > 0 && res_values.size() > ui.selected_res_id &&  // Verify res_values is initialized
                res_values[ui.selected_res_id].first == 1280 && res_values[ui.selected_res_id].second == 800 )
            {
                for( auto it = stream_enabled.begin(); it != stream_enabled.end(); ++it )
                {
                    if( it->second )
                    {
                        int selected_format_index = -1;
                        if( ui.selected_format_id.count( it->first ) > 0 )
                            selected_format_index = ui.selected_format_id.at( it->first );

                        if( format_values.count( it->first ) > 0 && selected_format_index > -1 )
                        {
                            auto formats = format_values.at( it->first );
                            if( formats.size() > selected_format_index )
                            {
                                auto format = formats[selected_format_index];
                                if( format == RS2_FORMAT_Z16 )
                                    return true;
                            }
                        }
                    }
                }
            }
        }

        return false;
    }

    bool subdevice_model::is_multiple_resolutions_supported() const
    {
        if( ! dev.supports( RS2_CAMERA_INFO_PRODUCT_LINE ) || ! s->supports( RS2_CAMERA_INFO_NAME ) )
            return false;
        if( std::string( dev.get_info( RS2_CAMERA_INFO_PRODUCT_LINE ) ) != "D500" ) return false;
        if( std::string( s->get_info( RS2_CAMERA_INFO_NAME ) ) != "Stereo Module" ) return false;

        // D585S: FW-side decimation always on, option not exposed.
        if( is_d585s() )
            return true;

        // Dual-color carries color on this sensor, at a resolution of its own. Other D500 split only
        // when the user-toggleable decimation is enabled.
        return has_color_streams() || is_decimation_enabled();
    }

    bool subdevice_model::is_d585s() const
    {
        return dev.supports( RS2_CAMERA_INFO_PRODUCT_ID )
            && std::string( dev.get_info( RS2_CAMERA_INFO_PRODUCT_ID ) ) == "0B6B";
    }

    bool subdevice_model::has_color_streams() const
    {
        return resolutions_per_stream.count( RS2_STREAM_COLOR ) > 0;
    }

    bool subdevice_model::ir_shares_depth_resolution() const
    {
        // Without decimation, dual-color IR delivers no frames at any resolution but depth's
        return has_color_streams() && ! is_decimation_enabled();
    }

    bool subdevice_model::is_selected_resolution( const video_stream_profile & profile ) const
    {
        auto it = ui.selected_stream_to_res.find( profile.stream_type() );
        return it != ui.selected_stream_to_res.end() && it->second == std::make_pair( profile.width(), profile.height() );
    }

    void subdevice_model::sync_ir_to_depth_resolution()
    {
        auto depth = ui.selected_stream_to_res.find( RS2_STREAM_DEPTH );
        if( depth != ui.selected_stream_to_res.end() && ir_shares_depth_resolution() )
            ui.selected_stream_to_res[RS2_STREAM_INFRARED] = depth->second;
    }

    bool subdevice_model::is_decimation_enabled() const
    {
        // Read the cached is_enabled() (kept fresh via on_options_changed) so this stays
        // cheap on the per-frame draw path.
        for( auto & ef : embedded_filters )
        {
            auto filter = ef->get_filter();
            if( ! filter || filter->get_type() != RS2_EMBEDDED_FILTER_TYPE_DECIMATION )
                continue;
            // Decimation is registered as a composite option, which intentionally does not carry
            // EMBEDDED_FILTER_ENABLED - the composite's own enabled field is the real state.
            if( ! filter->supports( RS2_OPTION_EMBEDDED_FILTER_ENABLED ) )
                return ef->is_decimation_filter_dpp_enabled();
            return ef->is_enabled();
        }
        return false;
    }

    void subdevice_model::refresh_multiple_resolutions_state()
    {
        const bool desired = is_multiple_resolutions_supported();
        if( desired == ui.is_multiple_resolutions ) return;
        // Don't toggle the mode mid-stream — the streaming pipeline was configured with
        // the current selection layout. It will re-sync on the next stop/start.
        if( streaming ) return;

        if( desired )
        {
            // Switching ON: seed the per-stream map from the current single-resolution
            // selection, then force the FW-mandated decimation defaults (depth 640x360,
            // IR 1280x720) so the combo boxes land on values the pipeline will accept.
            std::pair< int, int > current_res{ 0, 0 };
            if( ui.selected_res_id >= 0 && ui.selected_res_id < static_cast< int >( res_values.size() ) )
                current_res = res_values[ui.selected_res_id];

            for( auto & res_array : resolutions_per_stream )
            {
                auto & options = res_array.second;
                if( options.empty() )
                    continue;
                auto it = std::find( options.begin(), options.end(), current_res );
                ui.selected_stream_to_res[res_array.first] = ( it != options.end() ) ? *it : options.back();
            }
            apply_decimation_resolution_defaults();
        }
        else
        {
            // Switching OFF: map depth's per-stream resolution back into res_values, so the
            // single-resolution combo lands on the same choice the user was seeing.
            std::pair< int, int > target{ 0, 0 };
            auto it = ui.selected_stream_to_res.find( RS2_STREAM_DEPTH );
            if( it != ui.selected_stream_to_res.end() )
                target = it->second;

            int idx = -1;
            for( int i = 0; i < static_cast< int >( res_values.size() ); ++i )
            {
                if( res_values[i] == target ) { idx = i; break; }
            }
            if( idx < 0 && ! res_values.empty() )
                idx = static_cast< int >( res_values.size() ) - 1;
            ui.selected_res_id = idx;
        }

        ui.is_multiple_resolutions = desired;
        last_valid_ui = ui;
    }

    void subdevice_model::apply_decimation_resolution_defaults()
    {
        // Viewer-only convenience for the split-resolution UI: land the combo boxes on
        // the FW-mandated decimation pairing (see decimation_mandated_res) so streaming
        // starts cleanly. Dual-color carries color on this same sensor, so pin it too.
        // D585S has no decimation toggle, so its depth keeps the SDK default profile.
        if( ! is_decimation_enabled() )
            return;
        auto force = [&]( rs2_stream stream ) {
            auto res = decimation_mandated_res( stream );
            if( res.first == 0 || res.second == 0 ) return;
            auto it = resolutions_per_stream.find( stream );
            if( it == resolutions_per_stream.end() ) return;
            auto & options = it->second;
            if( std::find( options.begin(), options.end(), res ) == options.end() ) return;
            ui.selected_stream_to_res[stream] = res;
        };
        force( RS2_STREAM_DEPTH );
        force( RS2_STREAM_INFRARED );
        force( RS2_STREAM_COLOR );
    }

    std::pair<int, int> subdevice_model::get_max_resolution(rs2_stream stream) const
    {
        if (resolutions_per_stream.count(stream) > 0)
            return resolutions_per_stream.at(stream).back();

        std::stringstream error_message;
        error_message << "The stream ";
        error_message << rs2_stream_to_string(stream);
        error_message << " is not available with this sensor ";
        error_message << s->get_info(RS2_CAMERA_INFO_NAME);
        throw std::runtime_error(error_message.str());
    }

    void subdevice_model::select_resolution( int width, int height, rs2_stream stream )
    {
        if( ui.is_multiple_resolutions )
        {
            // (0, 0) indicates keep current resolution
            if( width != 0 && height != 0 && stream != RS2_STREAM_ANY )
                ui.selected_stream_to_res[stream] = { width, height };
        }
        else
        {
            for( int i = 0; i < res_values.size(); i++ )
            {
                auto kvp = res_values[i];
                if( kvp.first == width && kvp.second == height )
                    ui.selected_res_id = i;
            }
        }
    }

    std::vector<stream_profile> subdevice_model::get_selected_profiles(bool enforce_inter_stream_policies)
    {
        std::vector<stream_profile> results;
        if (ui.is_multiple_resolutions)
            sync_ir_to_depth_resolution();

        std::stringstream error_message;
        error_message << "The profile ";

        bool is_cal_profile = is_ir_calibration_profile();

        for (auto&& f : formats)
        {
            auto stream = f.first;
            if (stream_enabled[stream])
            {
                auto format = format_values[stream][ui.selected_format_id[stream]];

                auto fps = 0;
                if (show_single_fps_list)
                    fps = shared_fps_values[ui.selected_shared_fps_id];
                else
                    fps = fps_values_per_stream[stream][ui.selected_fps_id[stream]];

                for (auto&& p : profiles)
                {
                    if (auto vid_prof = p.as<video_stream_profile>())
                    {
                        if (res_values.size() > 0)
                        {
                            int width = 0;
                            int height = 0;
                            std::map<rs2_stream, std::pair<int, int>> stream_to_selected_resolution;
                            if (!ui.is_multiple_resolutions)
                            {
                                width = res_values[ui.selected_res_id].first;
                                height = res_values[ui.selected_res_id].second;
                                error_message << "\n{" << stream_display_names[stream] << ","
                                    << width << "x" << height << " at " << fps << "Hz, "
                                    << rs2_format_to_string(format) << "} ";
                            }
                            else
                            {
                                stream_to_selected_resolution[p.stream_type()] = ui.selected_stream_to_res[p.stream_type()];
  
                                error_message << "\n{" << stream_display_names[stream] << ","
                                    << stream_to_selected_resolution[p.stream_type()].first << "x" 
                                    << stream_to_selected_resolution[p.stream_type()].second << " at " << fps << "Hz, "
                                    << rs2_format_to_string(format) << "} ";
                            }

                            if (p.unique_id() == stream && p.fps() == fps && p.format() == format)
                            {
                                // permitting to add color stream profile to depth sensor
                                // when infrared calibration is active
                                if (is_cal_profile && p.stream_type() == RS2_STREAM_COLOR)
                                {
                                    auto max_color_res = get_max_resolution(RS2_STREAM_COLOR);
                                    if (vid_prof.width() == max_color_res.first && vid_prof.height() == max_color_res.second)
                                        results.push_back(p);
                                }
                                else
                                {
                                    if (!ui.is_multiple_resolutions)
                                    {
                                        // A perception stream runs at its own size: the picked profile of its rate and format
                                        if (perception ? &p == pick_perception_profile(stream)
                                                       : vid_prof.width() == width && vid_prof.height() == height)
                                            results.push_back(p);
                                    }
                                    else
                                    {
                                        std::pair<int, int> cur_res;
                                        cur_res = stream_to_selected_resolution[p.stream_type()];
                                        if (vid_prof.width() == cur_res.first && vid_prof.height() == cur_res.second)
                                            results.push_back(p);
                                    }
                                }
                            }
                        }
                    }
                    else
                    {
                        error_message << "\n{" << stream_display_names[stream] << ", at " << fps << "Hz, "
                            << rs2_format_to_string(format) << "} ";

                        if (p.fps() == fps &&
                            p.unique_id() == stream &&
                            p.format() == format)
                            results.push_back(p);
                    }
                }
            }
        }
        if (results.size() == 0 && enforce_inter_stream_policies)
        {
            error_message << " is unsupported!";
            throw std::runtime_error(error_message.str());
        }
        return results;
    }

    // Move-and-wait pattern: the first caller that enters takes ownership of the
    // future via std::move, so a concurrent second caller sees an invalid future
    // and returns immediately.  All current call sites (destructor, play(),
    // fw-update) are mutually exclusive flows, so at most one thread waits on
    // the background stop at any given time.
    //
    // NOTE: exceptions from the background stop propagate through the future
    // and are re-thrown here.  Callers that must not throw (e.g. destructor)
    // are responsible for their own try/catch around this call.
    void subdevice_model::wait_for_stop()
    {
        std::future< void > local;
        {
            std::lock_guard< std::mutex > lock(_stop_mutex);
            local = std::move(_stop_future);
        }
        if (local.valid())
            local.get();
    }

    bool subdevice_model::is_stopping()
    {
        std::lock_guard< std::mutex > lock( _stop_mutex );
        return _stop_future.valid() && _stop_future.wait_for( std::chrono::seconds( 0 ) ) != std::future_status::ready;
    }

    void subdevice_model::stop(std::shared_ptr<notifications_model> not_model)
    {
        if (not_model)
            not_model->add_log("Stopping streaming");

        // --- Immediate UI state (synchronous) ---
        streaming = false;
        _pause = false;
        stop_requested = false;

        if (ui.is_multiple_resolutions)
        {
            streaming_map.clear();
        }

        if (sensor_has_color_stream(profiles))
        {
            std::lock_guard< std::mutex > lock(detected_objects->mutex);
            detected_objects->clear();
            detected_objects->sensor_is_on = false;
        }
        // Separate check: on dual-RGB the one sensor carries both, so depth must still be handled
        if (sensor_has_depth_stream(profiles))
        {
            viewer.disable_measurements();
        }

        // --- Heavy operations (background) ---
        // Chain with any prior pending stop without blocking the caller:
        // move the old future into the lambda so it waits internally.
        std::lock_guard< std::mutex > lock(_stop_mutex);
        auto prev_stop = std::move(_stop_future);

        auto sensor_ptr = s;
        _stop_future = std::async(std::launch::async, [this, sensor_ptr, prev_stop = std::move(prev_stop)]() mutable
            {
                if (prev_stop.valid())
                    prev_stop.get();
                // Closing a sensor's last stream live already closed it
                bool const opened = ! sensor_ptr->get_active_streams().empty();

                if (opened)
                    sensor_ptr->stop();

                queues.foreach([&](frame_queue& q)
                    {
                        frame f;
                        while (q.poll_for_frame(&f));
                    });

                if (opened)
                    sensor_ptr->close();

                // Invalidate after close() so options whose read-only depends on is_opened() refresh correctly.
                _options_invalidated = true;
            });
    }

    bool subdevice_model::is_paused() const
    {
        return _pause.load();
    }

    void subdevice_model::pause()
    {
        _pause = true;
        auto playback_dev = dev.as<rs2::playback>();
        if (playback_dev && playback_dev.current_status() == RS2_PLAYBACK_STATUS_PLAYING)
        {
            playback_dev.pause();
        }
    }

    void subdevice_model::resume()
    {
        _pause = false;
        auto playback_dev = dev.as<rs2::playback>();
        if (playback_dev && playback_dev.current_status() == RS2_PLAYBACK_STATUS_PAUSED)
        {
            playback_dev.resume();
        }
    }

    //The function decides if specific frame should be sent to the syncer
    bool subdevice_model::is_synchronized_frame(viewer_model& viewer, const frame& f)
    {
        if (!viewer.is_3d_view || viewer.is_3d_depth_source(f) || viewer.is_3d_texture_source(f))
            return true;

        return false;
    }

    void subdevice_model::avoid_streaming_on_embedded_filters_not_matching_configuration() const
    {
        // check if sensor is depth
        // check if embedded decimation filter is ON
        // check if reolution is different from 640 X 360
        if (s->is<depth_sensor>())
            {
            auto current_depth_sensor = s->as<depth_sensor>();

            std::shared_ptr<embedded_filter_model> embedded_decimation = nullptr;
            for (auto& ef : embedded_filters)
            {
                if (ef->get_filter()->get_type() == RS2_EMBEDDED_FILTER_TYPE_DECIMATION)
                {
                    embedded_decimation = ef;
                    break;
                }
            }
            // The USB/composite-option Decimation filter never registers this scalar option - its
            // enable lives in the composite struct instead, so fall back to the editor's own
            // synced value for that case.
            bool decimation_enabled = false;
            if (embedded_decimation)
            {
                if (embedded_decimation->get_filter()->supports(RS2_OPTION_EMBEDDED_FILTER_ENABLED))
                    decimation_enabled = embedded_decimation->get_filter()->get_option(RS2_OPTION_EMBEDDED_FILTER_ENABLED) != 0;
                else
                    decimation_enabled = embedded_decimation->is_decimation_filter_dpp_enabled();
            }
            if (decimation_enabled)
            {
                // Guard uses the same per-SKU rule as the combo (decimation_restricts_stream):
                // 3C/2C - depth+IR+color all mandated; D585S - depth free, IR/color pinned only
                // when depth is 640x360. This prevents an API/profile-restore path bypassing the
                // combo constraints in draw_resolutions_combo_box_multiple_resolutions.
                if (decimation_restricts_stream(RS2_STREAM_DEPTH))
                {
                    std::pair<int, int> depth_res{ 0, 0 };
                    if (!ui.is_multiple_resolutions)
                        depth_res = res_values[ui.selected_res_id];
                    else
                        depth_res = ui.selected_stream_to_res.at(RS2_STREAM_DEPTH);
                    auto depth_mandated = decimation_mandated_res(RS2_STREAM_DEPTH);
                    if (depth_res != depth_mandated)
                        throw std::runtime_error(rsutils::string::from()
                            << "Cannot start streaming: Embedded Decimation filter to be used only with resolution "
                            << depth_mandated.first << "x" << depth_mandated.second << ".");
                }

                if (ui.is_multiple_resolutions)
                {
                    for (auto stream : { RS2_STREAM_INFRARED, RS2_STREAM_COLOR })
                    {
                        auto mandated = decimation_mandated_res(stream);
                        if (mandated.first == 0) continue;
                        if (!decimation_restricts_stream(stream)) continue;
                        auto it = ui.selected_stream_to_res.find(stream);
                        if (it == ui.selected_stream_to_res.end()) continue;
                        if (it->second != mandated)
                            throw std::runtime_error(rsutils::string::from()
                                << "Cannot start streaming: Embedded Decimation filter requires "
                                << rs2_stream_to_string(stream) << " at "
                                << mandated.first << "x" << mandated.second << ".");
                    }
                }
            }
        }
    }

    void subdevice_model::play(const std::vector<stream_profile>& profiles, viewer_model& viewer, std::shared_ptr<rs2::asynchronous_syncer> syncer)
    {
        wait_for_stop();
        avoid_streaming_on_embedded_filters_not_matching_configuration();
        set_extrinsics_from_depth_if_needed();

        std::stringstream ss;
        ss << "Starting streaming of ";
        for (size_t i = 0; i < profiles.size(); i++)
        {
            ss << profiles[i].stream_type();
            if (i < profiles.size() - 1) ss << ", ";
        }
        ss << "...";
        viewer.not_model->add_log(ss.str());

        auto enqueue = [&](frame f, int id)
        {
            {
                std::lock_guard< std::mutex > lock( viewer.ppf.frames_queue_mutex );
                auto queue = viewer.ppf.frames_queue.find( id );
                if( queue == viewer.ppf.frames_queue.end() )
                    return;

                queue->second.enqueue( f );
            }

            on_frame();
        };

        // The decoder needs every access unit in order, so decode ahead of the queues that drop frames. Decoded frames
        // bypass the syncer: the device cannot match their profile.
        auto h264 = std::make_shared< std::map< int, rs2::h264_decoder > >();
        if( rs2::h264_decoder::is_supported() )
            for( auto & p : profiles )
                if( p.format() == RS2_FORMAT_H264 )
                {
                    int const id = p.unique_id();
                    auto & decoder = ( *h264 )[id];
                    decoder.start( [&, id, enqueue, mapped = -1]( frame f ) mutable
                        {
                            if( f.get_profile().unique_id() != mapped )
                            {
                                mapped = f.get_profile().unique_id();
                                std::lock_guard< std::mutex > lock( viewer.streams_mutex );
                                viewer.streams_origin[mapped] = id;
                            }
                            enqueue( f, id );
                        } );
                }

        s->open(profiles);
        try {
            s->start([&, syncer, enqueue, h264](frame f)
                {
                    auto id = f.get_profile().unique_id();
                    auto decoder = h264->find( id );
                    // The synchronization condition here must match the condition inside render_loop()!
                    if( decoder != h264->end() )
                        decoder->second.invoke( f );
                    else if( viewer.synchronization_enable )
                        syncer->invoke( f );
                    else
                        enqueue( f, id );
                });
        }

        catch (...)
        {
            s->close();
            throw;
        }

        _options_invalidated = true;
        streaming = true;

        if (ui.is_multiple_resolutions)
        {
            for (size_t i = 0; i < profiles.size(); i++)
            {
                // IR that shares depth's resolution is listed in depth's section
                auto type = profiles[i].stream_type();
                streaming_map[type == RS2_STREAM_INFRARED && ir_shares_depth_resolution() ? RS2_STREAM_DEPTH : type] = true;
            }
        }

        if (sensor_has_color_stream(this->profiles))
        {
            std::lock_guard< std::mutex > lock(detected_objects->mutex);
            detected_objects->sensor_is_on = true;
        }
    }
    void subdevice_model::update(std::string& error_message, notifications_model& notifications)
    {
        // Two paths below are throttled while the user is actively writing options
        // (last_user_set_stopwatch < 500 ms):
        //   - the _options_invalidated branch posts a JSON-config save job, which is
        //     fine to skip during a drag (the worker coalesces anyway).
        //   - the per-frame get_option_value() polling shares the per-device USB bus
        //     with our async option-write worker and with options_watcher's 1 s poll
        //     cycle, so polling here would reintroduce the UI freeze the async dispatch
        //     is meant to fix.
        // The gate is scoped to just these two paths so that any other logic added to
        // update() in the future (or below this point) is not silently throttled.
        // `value` stays fresh during the gate via options_watcher -> on_options_changed.
        const bool user_writing = last_user_set_stopwatch.get_elapsed_ms() < 500;

        // Object Detection Distance can change outside the combo (another app, ROS, a FW reset). Follow it here, every frame,
        // so the overlay matches the camera even with the panel collapsed. While a combo write is pending,
        // value_as_float() returns the requested value, so this doesn't undo the user's choice. A recording's control
        // is fixed, so there only the combo sets the source.
        if( ! dev.is< playback >() )
        {
            auto it = options_metadata.find( RS2_OPTION_OBJECT_DETECTION_DISTANCE );
            auto const overlay = overlay_objects();
            if( overlay && it != options_metadata.end() && it->second.supported )
                overlay->distance_source
                    = follow_detection_distance_control( overlay->distance_source, it->second.value_as_float() );
        }

        if (!user_writing && _options_invalidated)
        {
            next_option = 0;
            _options_invalidated = false;

            // Capture by value so the worker stays UAF-safe even if `this` dies mid-save.
            // shared_ptrs keep the underlying processing blocks alive until the job runs.
            auto colorizer = depth_colorizer;
            auto yuy2      = yuy2rgb;
            auto m420      = m420_to_rgb;
            auto nv12      = nv12_to_rgb;
            auto y411_ptr  = y411;
            auto pp        = post_processing;
            config_save_worker::instance().post( this,
                [ colorizer, yuy2, m420, nv12, y411_ptr, pp ]
                {
                    save_processing_block_to_config_file( "colorizer",   colorizer );
                    save_processing_block_to_config_file( "yuy2rgb",     yuy2 );
                    save_processing_block_to_config_file( "m420_to_rgb", m420 );
                    save_processing_block_to_config_file( "nv12_to_rgb", nv12 );
                    save_processing_block_to_config_file( "y411",        y411_ptr );
                    for( auto & pbm : pp ) pbm->save_to_config_file();
                } );
        }

        if (!user_writing && next_option < supported_options.size())
        {
            auto next = supported_options[next_option];
            if (options_metadata.find(static_cast<rs2_option>(next)) != options_metadata.end())
            {
                auto& opt_md = options_metadata.at(static_cast<rs2_option>(next));
                opt_md.update_all_fields(error_message, notifications);

                if (next == RS2_OPTION_ENABLE_AUTO_EXPOSURE)
                {
                    auto old_ae_enabled = auto_exposure_enabled;
                    auto_exposure_enabled = opt_md.value_as_float() > 0;

                    if (!old_ae_enabled && auto_exposure_enabled)
                    {
                        try
                        {
                            if (s->is<roi_sensor>())
                            {
                                auto r = s->as<roi_sensor>().get_region_of_interest();
                                roi_rect.x = static_cast<float>(r.min_x);
                                roi_rect.y = static_cast<float>(r.min_y);
                                roi_rect.w = static_cast<float>(r.max_x - r.min_x);
                                roi_rect.h = static_cast<float>(r.max_y - r.min_y);
                            }
                        }
                        catch (...)
                        {
                            auto_exposure_enabled = false;
                        }
                    }
                }

                if (next == RS2_OPTION_STEREO_BASELINE)
                    opt_md.dev->stereo_baseline = opt_md.value_as_float();
            }

            next_option++;
        }
    }

    void subdevice_model::draw_options(const std::vector<rs2_option>& drawing_order,
        bool update_read_only_options, std::string& error_message,
        notifications_model& notifications)
    {
        for (auto& opt : drawing_order)
        {
            draw_option(opt, update_read_only_options, error_message, notifications);
        }

        for (auto i = 0; i < RS2_OPTION_COUNT; i++)
        {
            auto opt = static_cast<rs2_option>(i);
            if (viewer.is_option_skipped(opt)) continue;
            if (std::find(drawing_order.begin(), drawing_order.end(), opt) == drawing_order.end())
            {
                draw_option(opt, update_read_only_options, error_message, notifications);
            }
        }
    }

    bool subdevice_model::supports_on_chip_calib()
    {
        bool is_d400 = s->supports(RS2_CAMERA_INFO_PRODUCT_LINE) ?
            std::string(s->get_info(RS2_CAMERA_INFO_PRODUCT_LINE)) == "D400" : false;
        std::string fw_version = s->supports(RS2_CAMERA_INFO_FIRMWARE_VERSION) ?
            s->get_info(RS2_CAMERA_INFO_FIRMWARE_VERSION) : "";
        bool supported_fw = s->supports(RS2_CAMERA_INFO_FIRMWARE_VERSION) ?
            is_upgradeable("05.11.12.0", fw_version) : false;
        bool d400_on_chip_calib_supported = s->is<rs2::depth_sensor>() && is_d400 && supported_fw;

        bool is_d500 = s->supports(RS2_CAMERA_INFO_PRODUCT_LINE) ?
            std::string(s->get_info(RS2_CAMERA_INFO_PRODUCT_LINE)) == "D500" : false;
        bool is_depth_sensor = s->supports(RS2_CAMERA_INFO_NAME) ?
            std::string(s->get_info(RS2_CAMERA_INFO_NAME)) == "Stereo Module" : false;
        bool d500_on_chip_calib_supported = is_depth_sensor && is_d500;

        return d400_on_chip_calib_supported || d500_on_chip_calib_supported;
    }

    void subdevice_model::set_extrinsics_from_depth_if_needed()
    {
        std::string sensor_name = s->get_info(RS2_CAMERA_INFO_NAME);
        if (device_has_depth_mapping(dev) && (sensor_name == "Depth Mapping Camera" || perception))
        {
            //_labeled_point_cloud_to_depth_extrinsics
            stream_profile depth_profile;

            auto depth_sensor = dev.first<rs2::depth_sensor>();
            auto profiles = depth_sensor.get_stream_profiles();
            for (auto&& p : profiles)
            {
                if (p.stream_type() == RS2_STREAM_DEPTH)
                {
                    depth_profile = p;
                    break;
                }
            }
            stream_profile lpc_profile;
            profiles = s->get_stream_profiles();
            for (auto&& p : profiles)
            {
                if (p.stream_type() == RS2_STREAM_LABELED_POINT_CLOUD)
                {
                    lpc_profile = p;
                    break;
                }
            }
            if (depth_profile && lpc_profile)
                _extrinsics_from_depth = depth_profile.get_extrinsics_to(lpc_profile);
        }
    }

    bool subdevice_model::hide_resolutions(const stream_profile& profile) const
    {
        if (s->supports(RS2_CAMERA_INFO_NAME) &&
            s->get_info(RS2_CAMERA_INFO_NAME) == std::string("Depth Mapping Camera"))
        {
            if (auto vid_prof = profile.as<video_stream_profile>())
            {
                int width = vid_prof.width();
                int height = vid_prof.height();

                if ((width == 2880 && height == 32) || (width == 128 && height == 128))
                    return true;
            }
        }
        return false;
    }
}
